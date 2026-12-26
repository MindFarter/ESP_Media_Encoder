//! Brings one still drawing to life with a simple looping movement.

use crate::picture::Picture;
use serde::{Deserialize, Serialize};
use std::f32::consts::TAU;

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Motion {
    #[default]
    None,
    Spin,
    Swing,
    Bounce,
    Float,
    Pulse,
    Shake,
    Slide,
}

/// `amount` runs from 0 (barely moves) to 1 (moves a lot).
pub fn animate(still: &Picture, motion: Motion, count: usize, amount: f32) -> Vec<Picture> {
    if motion == Motion::None {
        return vec![still.clone()];
    }
    let amount = amount.clamp(0.0, 1.0);
    let (w, h) = (still.w as f32, still.h as f32);
    (0..count.max(2)).map(|f| {
        let t = f as f32 / count.max(2) as f32;
        let wave = (t * TAU).sin();
        // Turn, scale, shift, and the point it turns about.
        let (turn, scale, dx, dy, px, py) = match motion {
            Motion::Spin => (t * TAU, 1.0, 0.0, 0.0, w / 2.0, h / 2.0),
            Motion::Swing => (wave * amount * 0.9, 1.0, 0.0, 0.0, w / 2.0, h * 0.08),
            Motion::Bounce => (0.0, 1.0, 0.0, -(t * TAU / 2.0).sin() * amount * h * 0.4, 0.0, 0.0),
            Motion::Float => (0.0, 1.0, 0.0, wave * amount * h * 0.15, 0.0, 0.0),
            Motion::Pulse => (0.0, 1.0 - (1.0 - (t * TAU).cos()) * amount * 0.2, 0.0, 0.0, w / 2.0, h / 2.0),
            Motion::Shake => ((t * TAU * 3.0).sin() * amount * 0.3, 1.0, (t * TAU * 3.0).sin() * amount * w * 0.05, 0.0, w / 2.0, h / 2.0),
            Motion::Slide => (0.0, 1.0, (t * 2.0 - 1.0) * w, 0.0, 0.0, 0.0),
            Motion::None => unreachable!(),
        };
        let (s, c) = turn.sin_cos();
        let mut out = Picture::blank(still.w, still.h);
        for (i, p) in out.px.chunks_exact_mut(4).enumerate() {
            let x = (i % still.w) as f32 + 0.5 - px - dx;
            let y = (i / still.w) as f32 + 0.5 - py - dy;
            p.copy_from_slice(&sample(still, (x * c + y * s) / scale + px - 0.5, (y * c - x * s) / scale + py - 0.5));
        }
        out
    }).collect()
}

/// Blends the four nearest pixels.
fn sample(p: &Picture, x: f32, y: f32) -> [u8; 4] {
    let (x0, y0) = (x.floor(), y.floor());
    let mut sum = [0f32; 4];
    for (ox, oy) in [(0.0, 0.0), (1.0, 0.0), (0.0, 1.0), (1.0, 1.0)] {
        let (sx, sy) = (x0 + ox, y0 + oy);
        if sx < 0.0 || sy < 0.0 || sx >= p.w as f32 || sy >= p.h as f32 {
            continue;
        }
        let share = (1.0 - (x - sx).abs()) * (1.0 - (y - sy).abs());
        let c = &p.px[(sy as usize * p.w + sx as usize) * 4..][..4];
        let a = c[3] as f32 * share;
        (0..3).for_each(|i| sum[i] += c[i] as f32 * a);
        sum[3] += a;
    }
    if sum[3] < 0.5 {
        return [0; 4];
    }
    [0, 1, 2, 3].map(|i| if i == 3 { sum[3].round() as u8 } else { (sum[i] / sum[3]).round() as u8 })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_motion_moves_and_starts_in_place() {
        let mut p = Picture::blank(32, 32);
        for y in 8..20 {
            for x in 8..28 {
                p.px[(y * 32 + x) * 4..][..4].copy_from_slice(&[250, 90, 10, 255]);
            }
        }
        for m in [Motion::Spin, Motion::Swing, Motion::Bounce, Motion::Float, Motion::Pulse, Motion::Shake, Motion::Slide] {
            let f = animate(&p, m, 12, 0.5);
            assert_eq!(f.len(), 12);
            assert!(f[1] != f[2], "{m:?}");
            if m != Motion::Slide {
                assert!(f[0] == p, "{m:?}");
            }
        }
    }
}
