//! Picks the shared colour list for an animation and matches every pixel to it.

use crate::picture::Picture;
use std::collections::HashMap;

/// Colours are compared with transparency mixed in, so faint edge pixels matter less.
fn mixed(c: [u8; 4]) -> [f32; 4] {
    let a = c[3] as f32 / 255.0;
    [c[0] as f32 * a, c[1] as f32 * a, c[2] as f32 * a, c[3] as f32]
}

fn gap(a: &[f32; 4], b: &[f32; 4]) -> f32 {
    (0..4).map(|i| (a[i] - b[i]) * (a[i] - b[i])).sum()
}

fn nearest(p: &[f32; 4], list: &[[f32; 4]]) -> (usize, f32) {
    list.iter().enumerate().map(|(i, c)| (i, gap(p, c))).min_by(|a, b| a.1.total_cmp(&b.1)).unwrap()
}

pub struct Matched {
    pub palette: Vec<[u8; 4]>,
    pub frames: Vec<Vec<u8>>,
    /// Average colour error on a 0 to 255 scale.
    pub error: f32,
}

/// `steady` keeps a pixel's previous colour when it is within this many levels of the best match,
/// which stops video noise from flickering between two similar colours.
pub fn reduce(frames: &[Picture], colours: usize, steady: f32) -> Matched {
    let colours = colours.clamp(2, 256);
    let mut exact: HashMap<[u8; 4], u32> = HashMap::new();
    let mut clear = false;
    for px in frames.iter().flat_map(|f| f.px.chunks_exact(4)) {
        if px[3] == 0 {
            clear = true;
        } else {
            *exact.entry([px[0], px[1], px[2], px[3]]).or_default() += 1;
        }
    }
    let room = colours - clear as usize;
    let mut list = if exact.len() <= room { ranked(exact) } else { cluster(exact, room) };
    // Dark to light, because the smart compression expects neighbouring colours to be alike.
    list.sort_by_key(|c| { let m = mixed(*c); ((m[0] + 2.0 * m[1] + m[2]) as u32, *c) });
    if clear {
        list.insert(0, [0; 4]);
    }
    if list.is_empty() {
        list.push([0; 4]);
    }

    let centres: Vec<_> = list.iter().map(|c| mixed(*c)).collect();
    let mut seen: HashMap<[u8; 4], (usize, f32)> = HashMap::new();
    let mut out: Vec<Vec<u8>> = Vec::with_capacity(frames.len());
    let (mut total, mut n) = (0f64, 0u64);
    for f in frames {
        let old = out.last();
        let now = f.px.chunks_exact(4).enumerate().map(|(i, px)| {
            if px[3] == 0 {
                return 0;
            }
            let c = [px[0], px[1], px[2], px[3]];
            let (mut at, mut d) = *seen.entry(c).or_insert_with(|| nearest(&mixed(c), &centres));
            if let Some(o) = old.map(|o| o[i] as usize).filter(|o| *o != at && !(clear && *o == 0)) {
                let keep = gap(&mixed(c), &centres[o]);
                if keep.sqrt() <= d.sqrt() + steady {
                    (at, d) = (o, keep);
                }
            }
            total += d.sqrt() as f64;
            n += 1;
            at as u8
        }).collect();
        out.push(now);
    }
    Matched { palette: list, frames: out, error: (total / n.max(1) as f64) as f32 }
}

fn ranked(m: HashMap<[u8; 4], u32>) -> Vec<[u8; 4]> {
    let mut v: Vec<_> = m.into_iter().collect();
    v.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
    v.into_iter().map(|c| c.0).collect()
}

/// Weighted k-means with a fixed start, so the same input always gives the same file.
fn cluster(exact: HashMap<[u8; 4], u32>, want: usize) -> Vec<[u8; 4]> {
    let mut bins: HashMap<[u8; 4], ([f64; 4], f64)> = HashMap::new();
    for (c, n) in ranked(exact.clone()).into_iter().map(|c| (c, exact[&c])) {
        let m = mixed(c);
        let b = bins.entry(m.map(|v| v as u8 >> 3)).or_default();
        (0..4).for_each(|i| b.0[i] += m[i] as f64 * n as f64);
        b.1 += n as f64;
    }
    let mut pts: Vec<([f32; 4], f32)> = bins.into_values().map(|(s, n)| (s.map(|v| (v / n) as f32), n as f32)).collect();
    pts.sort_by(|a, b| b.1.total_cmp(&a.1).then_with(|| a.0.partial_cmp(&b.0).unwrap()));

    // Start from the commonest colour, then keep adding the one that is worst served.
    let mut centres = vec![pts[0].0];
    let mut far: Vec<f32> = pts.iter().map(|p| gap(&p.0, &centres[0])).collect();
    while centres.len() < want.min(pts.len()) {
        let i = (0..pts.len()).max_by(|a, b| (far[*a] * pts[*a].1.sqrt()).total_cmp(&(far[*b] * pts[*b].1.sqrt()))).unwrap();
        centres.push(pts[i].0);
        for (f, p) in far.iter_mut().zip(&pts) {
            *f = f.min(gap(&p.0, &pts[i].0));
        }
    }
    for _ in 0..20 {
        let mut sums = vec![([0f64; 4], 0f64); centres.len()];
        for (p, n) in &pts {
            let s = &mut sums[nearest(p, &centres).0];
            (0..4).for_each(|i| s.0[i] += p[i] as f64 * *n as f64);
            s.1 += *n as f64;
        }
        let next: Vec<_> = sums.iter().zip(&centres).map(|(s, c)| if s.1 > 0.0 { s.0.map(|v| (v / s.1) as f32) } else { *c }).collect();
        if next == centres {
            break;
        }
        centres = next;
    }
    centres.into_iter().map(|c| {
        let a = (c[3] / 255.0).max(1.0 / 255.0);
        let v = |x: f32| (x / a).round().clamp(0.0, 255.0) as u8;
        [v(c[0]), v(c[1]), v(c[2]), c[3].round().clamp(1.0, 255.0) as u8]
    }).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn few_colours_stay_exact() {
        let p = Picture { w: 3, h: 1, px: vec![10, 20, 30, 255, 0, 0, 0, 0, 200, 1, 2, 128] };
        let m = reduce(&[p.clone()], 16, 4.0);
        let back: Vec<u8> = m.frames[0].iter().flat_map(|i| m.palette[*i as usize]).collect();
        assert_eq!(back, p.px);
        assert_eq!(m.palette[0], [0; 4]);
    }

    #[test]
    fn many_colours_fit_the_limit() {
        let px = (0..4096u32).flat_map(|i| [(i % 256) as u8, (i / 16) as u8, 90, 255]).collect();
        let m = reduce(&[Picture { w: 64, h: 64, px }], 16, 0.0);
        assert!(m.palette.len() <= 16 && m.error < 60.0);
    }
}
