//! The `.lva` file format. See docs/FORMAT.md for the byte layout.

use crate::{smart, Result};
use flate2::{Compress, Compression, Decompress, FlushCompress, FlushDecompress};

pub const HEADER: usize = 32;
pub const MAX_SIDE: usize = 1024;
/// Furthest a tile may have moved since the previous frame, in pixels.
pub const REACH: i32 = 7;
const SYNC_TAIL: [u8; 4] = [0, 0, 0xff, 0xff];

/// Which compression a file may use. The player on the board understands both.
#[derive(Clone, Copy, Debug, Default, PartialEq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Effort {
    /// Try everything and keep the smallest file.
    #[default]
    Smallest,
    /// Only the older method, which is less work for the board.
    Fastest,
}

/// An animation in its final colours. Pixels are positions in `palette` (RGBA).
#[derive(Clone, Debug, PartialEq)]
pub struct Clip {
    pub w: usize,
    pub h: usize,
    pub frame_ms: u16,
    pub looped: bool,
    pub palette: Vec<[u8; 4]>,
    pub frames: Vec<Vec<u8>>,
}

#[derive(Clone, Copy, Debug)]
struct Grid {
    tile: usize,
    cols: usize,
    rows: usize,
    /// Row length in pixels after rounding up to whole tiles.
    stride: usize,
    height: usize,
}

impl Grid {
    fn new(w: usize, h: usize, tile: usize) -> Self {
        let (cols, rows) = (w.div_ceil(tile), h.div_ceil(tile));
        Grid { tile, cols, rows, stride: cols * tile, height: rows * tile }
    }
}

fn pixel(buf: &[u8], g: Grid, x: i32, y: i32) -> u8 {
    if x < 0 || y < 0 || x >= g.stride as i32 || y >= g.height as i32 {
        0
    } else {
        buf[y as usize * g.stride + x as usize]
    }
}

fn tile_matches(cur: &[u8], old: &[u8], g: Grid, tx: usize, ty: usize, dx: i32, dy: i32) -> bool {
    (0..g.tile).all(|y| {
        (0..g.tile).all(|x| {
            let (px, py) = (tx * g.tile + x, ty * g.tile + y);
            cur[py * g.stride + px] == pixel(old, g, px as i32 + dx, py as i32 + dy)
        })
    })
}

fn put_varint(out: &mut Vec<u8>, mut v: usize) {
    while v >= 0x80 {
        out.push(v as u8 | 0x80);
        v >>= 7;
    }
    out.push(v as u8);
}

fn get_varint(data: &[u8], at: &mut usize) -> Result<usize> {
    let mut v = 0;
    for shift in [0, 7, 14, 21] {
        let b = *data.get(*at).ok_or("file ends early")?;
        *at += 1;
        v |= ((b & 0x7f) as usize) << shift;
        if b & 0x80 == 0 {
            return Ok(v);
        }
    }
    Err("bad frame length".into())
}

fn deflate(z: &mut Compress, data: &[u8]) -> Result<Vec<u8>> {
    let mut out = Vec::with_capacity(data.len() + data.len() / 100 + 128);
    let start = z.total_in();
    loop {
        out.reserve(256);
        let used = (z.total_in() - start) as usize;
        z.compress_vec(&data[used..], &mut out, FlushCompress::Sync).map_err(|e| e.to_string())?;
        if (z.total_in() - start) as usize == data.len() && out.len() < out.capacity() {
            break;
        }
    }
    if !out.ends_with(&SYNC_TAIL) {
        return Err("compressor did not finish a frame".into());
    }
    out.truncate(out.len() - SYNC_TAIL.len());
    Ok(out)
}

fn encode(clip: &Clip, tile: usize, window_bits: u8) -> Result<Vec<u8>> {
    let g = Grid::new(clip.w, clip.h, tile);
    let bits: usize = if clip.palette.len() <= 16 { 4 } else { 8 };
    let mut out = vec![0u8; HEADER];
    out.extend(colours(clip));
    let mut vectors: Vec<(i32, i32)> = (-REACH..=REACH).flat_map(|y| (-REACH..=REACH).map(move |x| (x, y))).filter(|v| *v != (0, 0)).collect();
    vectors.sort_by_key(|(x, y)| x.abs() + y.abs());

    let mut z = Compress::new_with_window_bits(Compression::best(), false, window_bits);
    let mut old = vec![0u8; g.stride * g.height];
    for frame in &clip.frames {
        let mut cur = vec![0u8; old.len()];
        for y in 0..clip.h {
            cur[y * g.stride..y * g.stride + clip.w].copy_from_slice(&frame[y * clip.w..(y + 1) * clip.w]);
        }
        if cur == old {
            out.push(0);
            continue;
        }
        let mut payload = Vec::new();
        let mut last = (0, 0);
        for ty in 0..g.rows {
            let mut modes = vec![0u8; g.cols.div_ceil(4)];
            let (mut moved, mut fresh) = (Vec::new(), Vec::new());
            for tx in 0..g.cols {
                let same = |v: (i32, i32)| tile_matches(&cur, &old, g, tx, ty, v.0, v.1);
                let mode = if same((0, 0)) {
                    0
                } else if let Some(v) = std::iter::once(last).chain(vectors.iter().copied()).find(|v| same(*v)) {
                    last = v;
                    moved.push(((v.1 + REACH) * (2 * REACH + 1) + v.0 + REACH) as u8);
                    1
                } else {
                    let px: Vec<u8> = (0..tile).flat_map(|y| {
                        let at = (ty * tile + y) * g.stride + tx * tile;
                        cur[at..at + tile].to_vec()
                    }).collect();
                    if bits == 4 {
                        fresh.extend(px.chunks(2).map(|p| p[0] | p[1] << 4));
                    } else {
                        fresh.extend(px);
                    }
                    2
                };
                modes[tx / 4] |= mode << (tx % 4 * 2);
            }
            payload.extend(modes);
            payload.extend(moved);
            payload.extend(fresh);
        }
        let packed = deflate(&mut z, &payload)?;
        put_varint(&mut out, packed.len());
        out.extend(packed);
        old = cur;
    }

    seal(&mut out, clip, 1, [tile as u8, window_bits, bits as u8]);
    Ok(out)
}

fn colours(clip: &Clip) -> Vec<u8> {
    clip.palette.iter().flat_map(|c| [c[2], c[1], c[0], c[3]]).collect() // LVGL keeps colours as B, G, R, A
}

/// Fills in the header of a finished file.
fn seal(out: &mut [u8], clip: &Clip, method: u8, how: [u8; 3]) {
    let mut head = Vec::with_capacity(HEADER);
    head.extend(b"LVA1");
    head.extend([method, HEADER as u8]);
    for v in [clip.w, clip.h, clip.frames.len(), clip.frame_ms as usize, clip.palette.len()] {
        head.extend((v as u16).to_le_bytes());
    }
    head.extend(how);
    head.push(clip.looped as u8);
    head.extend((out.len() as u32).to_le_bytes());
    head.extend([0; 4]);
    out[..28].copy_from_slice(&head);
    let crc = checksum(out);
    out[28..32].copy_from_slice(&crc.to_le_bytes());
}

fn encode_smart(clip: &Clip, tile: usize) -> Vec<u8> {
    let mut out = vec![0u8; HEADER];
    out.extend(colours(clip));
    out.extend(smart::encode(clip, tile));
    seal(&mut out, clip, 2, [tile as u8, 0, 0]);
    out
}

/// CRC32 of the whole file, skipping the four bytes that hold it.
fn checksum(file: &[u8]) -> u32 {
    let mut h = crc32fast::Hasher::new();
    h.update(&file[..28]);
    h.update(&file[HEADER..]);
    h.finalize()
}

/// Tries every useful way to store the clip, keeps the smallest file, and proves it decodes.
pub fn encode_best(clip: &Clip, effort: Effort) -> Result<Vec<u8>> {
    check(clip)?;
    let mut best: Option<Vec<u8>> = None;
    // Small windows first: a bigger one costs the board RAM, so it must earn its place.
    for window in [10, 12, 15] {
        if window == 15 && clip.w * clip.h <= 64 * 64 {
            continue;
        }
        for tile in [4, 8] {
            let file = encode(clip, tile, window)?;
            let limit = best.as_ref().map_or(usize::MAX, |b| if b[17] < window { b.len() * 97 / 100 } else { b.len() });
            if file.len() < limit {
                best = Some(file);
            }
        }
    }
    if effort == Effort::Smallest {
        best = best.into_iter().chain([8, 16].map(|t| encode_smart(clip, t))).min_by_key(Vec::len);
    }
    let best = best.ok_or("nothing to encode")?;
    if decode(&best)? != *clip {
        return Err("the finished file did not match the preview, so it was not saved".into());
    }
    Ok(best)
}

fn check(c: &Clip) -> Result<()> {
    if c.w == 0 || c.h == 0 || c.w > MAX_SIDE || c.h > MAX_SIDE {
        return Err(format!("size must be 1 to {MAX_SIDE} pixels each way"));
    }
    if c.frames.is_empty() || c.frames.len() > u16::MAX as usize || c.frame_ms == 0 {
        return Err("an animation needs at least one frame and a speed".into());
    }
    if c.palette.is_empty() || c.palette.len() > 256 {
        return Err("an animation needs 1 to 256 colours".into());
    }
    if c.frames.iter().any(|f| f.len() != c.w * c.h || f.iter().any(|p| *p as usize >= c.palette.len())) {
        return Err("a frame does not fit the animation".into());
    }
    Ok(())
}

/// Which compression a file uses: 1 is DEFLATE, 2 is smart.
pub fn method(file: &[u8]) -> u8 {
    file[4]
}

/// Board memory needed to play a file: colour list, pixels, working memory and state.
/// Must match lva_work_size() and the allocations in player/lv_lva.c.
pub fn ram_needed(file: &[u8]) -> usize {
    let u16_at = |i: usize| u16::from_le_bytes([file[i], file[i + 1]]) as usize;
    if method(file) == 2 {
        let (w, h) = (u16_at(6), u16_at(8));
        return 1024 + w * h + smart::memory(u16_at(14)) + w * (file[16] as usize + REACH as usize + 1) + 160;
    }
    let g = Grid::new(u16_at(6), u16_at(8), file[16] as usize);
    1024 + g.stride * g.height + (1 << file[17]) + g.stride * (g.tile + REACH as usize) + 160
}

pub fn decode(file: &[u8]) -> Result<Clip> {
    if file.len() < HEADER || &file[..4] != b"LVA1" || !matches!(file[4], 1 | 2) || file[5] as usize != HEADER {
        return Err("this is not an .lva file this version can open".into());
    }
    let u16_at = |i: usize| u16::from_le_bytes([file[i], file[i + 1]]) as usize;
    let u32_at = |i: usize| u32::from_le_bytes([file[i], file[i + 1], file[i + 2], file[i + 3]]);
    let (w, h, count, frame_ms, colours) = (u16_at(6), u16_at(8), u16_at(10), u16_at(12), u16_at(14));
    let (tile, window, bits) = (file[16] as usize, file[17], file[18]);
    let good = (1..=MAX_SIDE).contains(&w) && (1..=MAX_SIDE).contains(&h) && count > 0 && frame_ms > 0
        && (1..=256).contains(&colours)
        && match file[4] {
            1 => matches!(tile, 4 | 8) && (9..=15).contains(&window) && (bits == 8 || bits == 4 && colours <= 16),
            _ => matches!(tile, 8 | 16) && window == 0 && bits == 0,
        }
        && u32_at(20) as usize == file.len() && file.len() >= HEADER + colours * 4;
    if !good || checksum(file) != u32_at(28) {
        return Err("this .lva file is damaged".into());
    }
    if w * h * count > 1 << 29 {
        return Err("this .lva file is too large to open".into());
    }
    let palette = file[HEADER..HEADER + colours * 4].chunks(4).map(|c| [c[2], c[1], c[0], c[3]]).collect();
    let (frame_ms, looped) = (frame_ms as u16, file[19] & 1 != 0);
    if file[4] == 2 {
        let frames = smart::decode(&file[HEADER + colours * 4..], w, h, tile, colours, count).ok_or("damaged frame")?;
        return Ok(Clip { w, h, frame_ms, looped, palette, frames });
    }
    let g = Grid::new(w, h, tile);
    let tile_bytes = tile * tile * bits as usize / 8;
    let most = g.rows * (g.cols.div_ceil(4) + g.cols * tile_bytes);
    let mut at = HEADER + colours * 4;
    let mut z = Decompress::new_with_window_bits(false, window);
    let mut old = vec![0u8; g.stride * g.height];
    let mut frames = Vec::with_capacity(count);
    for _ in 0..count {
        let len = get_varint(file, &mut at)?;
        let packed = file.get(at..at + len).ok_or("file ends early")?;
        at += len;
        if len > 0 {
            let mut packed = packed.to_vec();
            packed.extend(SYNC_TAIL);
            // One spare byte, so a payload that is too long is noticed.
            let mut payload = Vec::with_capacity(most + 1);
            z.decompress_vec(&packed, &mut payload, FlushDecompress::Sync).map_err(|_| "damaged frame")?;
            old = apply(&payload, &old, g, bits, colours)?;
        }
        frames.push((0..h).flat_map(|y| old[y * g.stride..y * g.stride + w].to_vec()).collect());
    }
    if at != file.len() {
        return Err("unexpected data at the end of the file".into());
    }
    Ok(Clip { w, h, frame_ms, looped, palette, frames })
}

fn apply(payload: &[u8], old: &[u8], g: Grid, bits: u8, colours: usize) -> Result<Vec<u8>> {
    let mut left = payload;
    let mut take = |n: usize| -> Result<&[u8]> {
        let (a, b) = left.split_at_checked(n).ok_or("damaged frame")?;
        left = b;
        Ok(a)
    };
    let mut new = old.to_vec();
    for ty in 0..g.rows {
        let modes = take(g.cols.div_ceil(4))?;
        let mode = |tx: usize| modes[tx / 4] >> (tx % 4 * 2) & 3;
        for tx in (0..g.cols).filter(|t| mode(*t) == 1) {
            let v = take(1)?[0] as i32;
            let (dx, dy) = (v % (2 * REACH + 1) - REACH, v / (2 * REACH + 1) - REACH);
            if dy > REACH {
                return Err("damaged frame".into());
            }
            for y in ty * g.tile..(ty + 1) * g.tile {
                for x in tx * g.tile..(tx + 1) * g.tile {
                    new[y * g.stride + x] = pixel(old, g, x as i32 + dx, y as i32 + dy);
                }
            }
        }
        for tx in (0..g.cols).filter(|t| mode(*t) >= 2) {
            if mode(tx) == 3 {
                return Err("damaged frame".into());
            }
            let raw = take(g.tile * g.tile * bits as usize / 8)?;
            for i in 0..g.tile * g.tile {
                let p = if bits == 4 { raw[i / 2] >> (i % 2 * 4) & 15 } else { raw[i] };
                if p as usize >= colours {
                    return Err("damaged frame".into());
                }
                new[(ty * g.tile + i / g.tile) * g.stride + tx * g.tile + i % g.tile] = p;
            }
        }
    }
    if left.is_empty() { Ok(new) } else { Err("damaged frame".into()) }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A block sliding over a noisy background, with a hold frame and odd sizes.
    pub fn sample(w: usize, h: usize, colours: usize) -> Clip {
        let palette = (0..colours).map(|i| [i as u8, 255 - i as u8, 7, 255]).collect();
        let mut seed = 1u32;
        let mut rnd = || { seed = seed.wrapping_mul(1664525).wrapping_add(1013904223); (seed >> 16) as usize };
        let back: Vec<u8> = (0..w * h).map(|_| (rnd() % colours) as u8).collect();
        let mut frames: Vec<Vec<u8>> = (0..12).map(|f| (0..w * h).map(|i| {
            let (x, y) = (i % w, i / w);
            if x >= f * 3 && x < f * 3 + 9 && y > 2 { (colours - 1) as u8 } else { back[(y * w + (x + f * 5) % w) % back.len()] }
        }).collect()).collect();
        frames[6] = frames[5].clone();
        Clip { w, h, frame_ms: 83, looped: true, palette, frames }
    }

    const BOTH: [Effort; 2] = [Effort::Smallest, Effort::Fastest];

    #[test]
    fn every_shape_round_trips() {
        for (w, h) in [(1, 1), (10, 10), (33, 17), (50, 50), (100, 70)] {
            for colours in [1, 2, 3, 16, 17, 256] {
                let c = sample(w, h, colours);
                for tile in [8, 16] {
                    assert!(decode(&encode_smart(&c, tile)).unwrap() == c, "smart {w}x{h} {colours} {tile}");
                }
                for e in BOTH {
                    assert!(decode(&encode_best(&c, e).unwrap()).unwrap() == c, "{e:?} {w}x{h} {colours}");
                }
            }
        }
    }

    #[test]
    fn smallest_is_never_larger() {
        for colours in [2, 16, 256] {
            let c = sample(50, 50, colours);
            let [s, f] = BOTH.map(|e| encode_best(&c, e).unwrap());
            assert!(s.len() <= f.len() && method(&f) == 1);
        }
    }

    #[test]
    fn damaged_files_are_refused() {
        for good in [encode_best(&sample(33, 17, 16), Effort::Fastest).unwrap(), encode_smart(&sample(33, 17, 16), 8)] {
            for i in 0..good.len() {
                let mut bad = good.clone();
                bad[i] ^= 0x10;
                assert!(decode(&bad).is_err(), "byte {i}");
                assert!(decode(&good[..i]).is_err(), "cut at {i}");
            }
        }
    }

    #[test]
    fn damage_behind_a_good_checksum_does_no_harm() {
        for good in [encode_best(&sample(33, 17, 10), Effort::Fastest).unwrap(), encode_smart(&sample(33, 17, 10), 16)] {
            for i in HEADER..good.len() {
                for v in [0x01, 0x80, 0xff] {
                    let mut bad = good.clone();
                    bad[i] ^= v;
                    let crc = checksum(&bad);
                    bad[28..32].copy_from_slice(&crc.to_le_bytes());
                    if let Ok(c) = decode(&bad) {
                        assert!(check(&c).is_ok());
                    }
                }
            }
        }
    }

    #[test]
    fn a_hold_frame_costs_about_nothing() {
        let c = sample(50, 50, 16);
        let mut longer = c.clone();
        longer.frames.extend(vec![c.frames.last().unwrap().clone(); 10]);
        for (e, most) in [(Effort::Fastest, 10), (Effort::Smallest, 10)] {
            assert!(encode_best(&longer, e).unwrap().len() <= encode_best(&c, e).unwrap().len() + most);
        }
    }
}
