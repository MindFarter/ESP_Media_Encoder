//! The `.lvv` streaming format, for films and cameras. See docs/STREAMING.md for the byte layout.
//!
//! The picture is cut into 16 x 16 blocks. Each one is kept, moved, or sent again. The blocks that are
//! sent sit side by side in one ordinary JPEG picture. The encoder follows exactly what the board will
//! show, so mistakes cannot build up.

use crate::jpeg::{self, Tables};
use serde::{Deserialize, Serialize};

pub const BLOCK: usize = 16;
/// Furthest a block may have moved since the last frame, in pixels.
pub const REACH: i32 = 15;
pub const MAX_SIDE: usize = 1024;
/// Blocks below this brightness count as dark.
const DARK: f32 = 48.0;
/// Blocks whose pixels differ less than this from their average count as smooth.
const SMOOTH: f32 = 10.0;
/// Biggest record a player has to accept.
pub const MAX_RECORD: usize = 1 << 18;
/// Sound samples in one record: 32 ms at 32 kHz.
pub const SAMPLES: usize = 1024;

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Quality {
    Small,
    #[default]
    Balanced,
    Best,
}

impl Quality {
    /// JPEG quality, and how different a block may look before it is sent again.
    fn numbers(self) -> (u32, f32) {
        match self {
            Quality::Small => (45, 30.0),
            Quality::Balanced => (75, 12.0),
            Quality::Best => (85, 8.0),
        }
    }
}

/// One frame as FFmpeg gives it: brightness at full size, then the two colours at half size.
pub struct Yuv<'a> {
    pub y: &'a [u8],
    pub u: &'a [u8],
    pub v: &'a [u8],
}

impl<'a> Yuv<'a> {
    pub fn new(data: &'a [u8], w: usize, h: usize) -> Self {
        let (y, rest) = data.split_at(w * h);
        let (u, v) = rest.split_at(w * h / 4);
        Yuv { y, u, v }
    }
}

pub struct Head {
    pub w: usize,
    pub h: usize,
    pub frame_us: u32,
    /// 0 when it is not known yet, or for a camera.
    pub frames: u32,
    pub length_ms: u32,
    /// Samples a second, and how many channels. 0 for no sound.
    pub rate: u16,
    pub channels: u8,
    pub live: bool,
    /// Where the list of starting points is, or 0.
    pub index_at: u64,
}

/// Everything a player needs before the first record.
pub fn header(h: &Head, quality: Quality) -> Vec<u8> {
    let tables = Tables::new(quality.numbers().0).to_bytes();
    let mut out = Vec::with_capacity(40 + tables.len());
    out.extend(b"LVV1");
    out.extend([1, (h.channels > 0) as u8 | (h.live as u8) << 1]);
    out.extend(((40 + tables.len()) as u16).to_le_bytes());
    out.extend((h.w as u16).to_le_bytes());
    out.extend((h.h as u16).to_le_bytes());
    out.extend(h.frame_us.to_le_bytes());
    out.extend(h.frames.to_le_bytes());
    out.extend(h.length_ms.to_le_bytes());
    out.extend(h.rate.to_le_bytes());
    out.extend([h.channels, 0]);
    out.extend(h.index_at.to_le_bytes());
    out.extend([0; 4]);
    out.extend(tables);
    let crc = crc32fast::hash(&out);
    out[36..40].copy_from_slice(&crc.to_le_bytes());
    out
}

/// Kinds of record: a full picture, changes only, sound, and the end.
pub const FULL: u8 = b'K';
pub const CHANGES: u8 = b'P';
pub const SOUND: u8 = b'A';
pub const END: u8 = b'E';

pub fn record(kind: u8, at_ms: u32, data: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(8 + data.len());
    out.extend((kind as u32 | (data.len() as u32) << 8).to_le_bytes());
    out.extend(at_ms.to_le_bytes());
    out.extend(data);
    out
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Work {
    pub full: bool,
    pub sent: usize,
    pub moved: usize,
    pub blocks: usize,
}

impl Work {
    /// Rough time an ESP32-S3 needs for this frame, in milliseconds.
    /// From a real Waveshare ESP32-S3-Pico: v0.1.0 took 0.31 ms for each block that was sent. v0.1.1 should be faster, but has not been timed yet.
    pub fn board_ms(&self) -> f32 {
        self.sent as f32 * SENT_MS + self.moved as f32 * MOVED_MS
    }
}
pub const SENT_MS: f32 = 0.25;
pub const MOVED_MS: f32 = 0.055;

/// What the board is showing, in full size brightness and colour.
struct Shown {
    y: Vec<u8>,
    u: Vec<u8>,
    v: Vec<u8>,
}

pub struct Encoder {
    w: usize,
    h: usize,
    tables: Tables,
    limit: f32,
    /// How much time the board still owes after the last frames, in milliseconds.
    owed: f32,
    frame_ms: f32,
    shown: Shown,
    vectors: Vec<(i32, i32)>,
    started: bool,
    board: Option<Vec<u16>>,
}

#[derive(Clone, Copy)]
struct Place {
    x: usize,
    y: usize,
}

impl Encoder {
    /// Width and height must be whole blocks.
    pub fn new(w: usize, h: usize, frame_ms: f32, quality: Quality) -> Self {
        assert!(w % BLOCK == 0 && h % BLOCK == 0 && w > 0 && h > 0 && w <= MAX_SIDE && h <= MAX_SIDE);
        let (q, limit) = quality.numbers();
        let blank = |v| vec![v; w * h];
        Encoder {
            w, h, tables: Tables::new(q), limit, owed: 0.0, frame_ms,
            shown: Shown { y: blank(0), u: blank(128), v: blank(128) },
            vectors: vec![(0, 0); w * h / 256], started: false, board: None,
        }
    }

    /// How far a block of the new frame is from the shown picture `d` pixels away.
    /// Gives up, returning infinity, once it is worse than `most`.
    fn gap(&self, f: &Yuv, p: Place, d: (i32, i32), most: f32) -> f32 {
        let (sx, sy) = (p.x as i32 + d.0, p.y as i32 + d.1);
        if sx < 0 || sy < 0 || sx as usize + BLOCK > self.w || sy as usize + BLOCK > self.h {
            return f32::INFINITY;
        }
        let (sx, sy) = (sx as usize, sy as usize);
        let mut sum = 0u32;
        for r in 0..BLOCK {
            let a = &f.y[(p.y + r) * self.w + p.x..][..BLOCK];
            let b = &self.shown.y[(sy + r) * self.w + sx..][..BLOCK];
            sum += a.iter().zip(b).map(|(a, b)| { let d = *a as i32 - *b as i32; (d * d) as u32 }).sum::<u32>();
            if sum as f32 > most * 256.0 {
                return f32::INFINITY;
            }
        }
        sum as f32 / 256.0
    }

    /// The stricter test: no small patch may be far off, and the colour must match too.
    fn looks_same(&self, f: &Yuv, p: Place, d: (i32, i32), limit: f32) -> bool {
        if self.gap(f, p, d, limit) > limit {
            return false;
        }
        let (sx, sy) = ((p.x as i32 + d.0) as usize, (p.y as i32 + d.1) as usize);
        for patch in 0..16 {
            let (ox, oy) = (patch % 4 * 4, patch / 4 * 4);
            let mut sum = 0i32;
            for r in 0..4 {
                for c in 0..4 {
                    let d = f.y[(p.y + oy + r) * self.w + p.x + ox + c] as i32 - self.shown.y[(sy + oy + r) * self.w + sx + ox + c] as i32;
                    sum += d * d;
                }
            }
            if sum as f32 > limit * 5.0 * 16.0 {
                return false;
            }
        }
        let mut sum = 0i32;
        for r in 0..8 {
            for c in 0..8 {
                let (n, o) = ((p.y / 2 + r) * self.w / 2 + p.x / 2 + c, (sy + r * 2) * self.w + sx + c * 2);
                let (a, b) = (f.u[n] as i32 - self.shown.u[o] as i32, f.v[n] as i32 - self.shown.v[o] as i32);
                sum += a * a + b * b;
            }
        }
        sum as f32 <= limit * 64.0
    }

    /// How far the light and colour of small patches are off, as a mean square. Film grain evens out within a patch, so only real changes count.
    fn drift(&self, f: &Yuv, p: Place) -> f32 {
        let mut sum = 0f32;
        for patch in 0..16 {
            let (x, y) = (p.x + patch % 4 * 4, p.y + patch / 4 * 4);
            let mut off = 0i32;
            for r in 0..4 {
                let at = (y + r) * self.w + x;
                off += f.y[at..at + 4].iter().zip(&self.shown.y[at..at + 4]).map(|(a, b)| *a as i32 - *b as i32).sum::<i32>();
            }
            sum += (off * off) as f32 / 4096.0;
        }
        for patch in 0..4 {
            let (x, y) = (p.x / 2 + patch % 2 * 4, p.y / 2 + patch / 2 * 4);
            let (mut u, mut v) = (0i32, 0i32);
            for i in 0..16 {
                let (n, o) = ((y + i / 4) * self.w / 2 + x + i % 4, (y + i / 4) * 2 * self.w + (x + i % 4) * 2);
                u += f.u[n] as i32 - self.shown.u[o] as i32;
                v += f.v[n] as i32 - self.shown.v[o] as i32;
            }
            sum += (u * u + v * v) as f32 / 1024.0;
        }
        sum
    }

    /// How far off a block is now, and how far off it would be if it were sent again. Brightness and colour together.
    fn gain(&self, f: &Yuv, p: Place, fine: bool) -> (i32, i32) {
        let mut scan = jpeg::Scan::new(&self.tables);
        let (mut now, mut then) = (0, 0);
        for k in 0..6 {
            // Four blocks of brightness, then one for each colour, which is kept at full size in `shown`.
            let (part, new, old, w, x, y) = match k {
                4 => (1, f.u, &self.shown.u, self.w / 2, p.x / 2, p.y / 2),
                5 => (2, f.v, &self.shown.v, self.w / 2, p.x / 2, p.y / 2),
                _ => (0, f.y, &self.shown.y, self.w, p.x + k % 2 * 8, p.y + k / 2 * 8),
            };
            let (step, much) = if part > 0 { (2, 4) } else { (1, 1) };
            let want: [u8; 64] = std::array::from_fn(|i| new[(y + i / 8) * w + x + i % 8]);
            let sent = scan.block(part, &want, fine);
            for i in 0..64 {
                let have = old[(y + i / 8) * step * self.w + (x + i % 8) * step];
                now += (have as i32 - want[i] as i32).pow(2) * much;
                then += (sent[i] as i32 - want[i] as i32).pow(2) * much;
            }
        }
        (now, then)
    }

    /// Looks near likely places first, then in shrinking steps around the best one.
    fn search(&self, f: &Yuv, p: Place, guesses: &[(i32, i32)]) -> (i32, i32) {
        let mut best = ((0, 0), self.gap(f, p, (0, 0), f32::INFINITY));
        let attempt = |d: (i32, i32), best: &mut ((i32, i32), f32)| {
            if d.0.abs() <= REACH && d.1.abs() <= REACH && d != best.0 {
                let g = self.gap(f, p, d, best.1);
                if g < best.1 {
                    *best = (d, g);
                }
            }
        };
        guesses.iter().for_each(|g| attempt(*g, &mut best));
        for step in [8, 4, 2, 1, 1] {
            let c = best.0;
            for (dx, dy) in [(-1, -1), (0, -1), (1, -1), (-1, 0), (1, 0), (-1, 1), (0, 1), (1, 1)] {
                attempt((c.0 + dx * step, c.1 + dy * step), &mut best);
            }
        }
        best.0
    }

    /// Encodes one frame. `full` asks for a picture that needs nothing before it.
    pub fn frame(&mut self, f: &Yuv, full: bool) -> (Vec<u8>, Work) {
        let (cols, rows) = (self.w / BLOCK, self.h / BLOCK);
        let place = |i: usize| Place { x: i % cols * BLOCK, y: i / cols * BLOCK };
        let mut full = full || !self.started;
        self.started = true;
        // When the board is falling behind, let more small changes go by.
        let relax = 1.0 + (self.owed / 60.0).clamp(0.0, 3.0);

        // How bright each block is, and how much its pixels differ from that.
        let look: Vec<(f32, f32)> = (0..cols * rows).map(|i| {
            let p = place(i);
            let (mut sum, mut squares) = (0u32, 0u32);
            for r in 0..BLOCK {
                for v in &f.y[(p.y + r) * self.w + p.x..][..BLOCK] {
                    sum += *v as u32;
                    squares += *v as u32 * *v as u32;
                }
            }
            let light = sum as f32 / 256.0;
            (light, (squares as f32 / 256.0 - light * light).max(0.0).sqrt())
        }).collect();
        // Squares show in the dark and on smooth things such as clouds, sky and sand. Leaves and grass hide them.
        let fine = |i: usize| look[i].0 < DARK || look[i].1 < SMOOTH;

        let mut modes = vec![2u8; cols * rows];
        let mut vectors = vec![(0, 0); cols * rows];
        if !full {
            for i in 0..cols * rows {
                let p = place(i);
                let (light, rough) = look[i];
                // Eyes notice small changes in the dark and on smooth things, so be stricter there.
                let limit = self.limit * relax * (light / 50.0).clamp(0.2, 1.0) * (rough / SMOOTH).clamp(0.4, 1.0);
                if self.looks_same(f, p, (0, 0), limit) {
                    // While the board has time to spare, a block is also sent again for a small difference,
                    // but only when that brings it closer.
                    let strict = (light * 0.01).clamp(0.15, 0.6) * relax * self.limit / 12.0;
                    let better = || { let (now, then) = self.gain(f, p, fine(i)); then * 10 <= now * 7 };
                    if relax > 1.5 || self.drift(f, p) < strict || !better() {
                        modes[i] = 0;
                    }
                    continue;
                }
                let near = |ok: bool, j: usize| if ok { vectors[j] } else { (0, 0) };
                let guesses = [self.vectors[i], near(i % cols > 0, i.wrapping_sub(1)), near(i >= cols, i.wrapping_sub(cols))];
                let v = self.search(f, p, &guesses);
                vectors[i] = v;
                if v != (0, 0) && self.looks_same(f, p, v, limit) {
                    modes[i] = 1;
                }
            }
            // A cut to a new scene may as well be a starting point.
            if modes.iter().filter(|m| **m == 2).count() * 100 > modes.len() * 92 {
                full = true;
                modes.fill(2);
            }
        }

        let mut out = vec![0u8; if full { 0 } else { modes.len().div_ceil(4) }];
        if !full {
            modes.iter().enumerate().for_each(|(i, m)| out[i / 4] |= m << (i % 4 * 2));
            for (_, v) in modes.iter().zip(&vectors).filter(|(m, _)| **m == 1) {
                out.extend([v.0 as i8 as u8, v.1 as i8 as u8]);
            }
        }
        let mut next = Shown { y: self.shown.y.clone(), u: self.shown.u.clone(), v: self.shown.v.clone() };
        let mut scan = jpeg::Scan::new(&self.tables);
        for (i, m) in modes.iter().enumerate() {
            let p = place(i);
            if *m == 1 {
                let (sx, sy) = ((p.x as i32 + vectors[i].0) as usize, (p.y as i32 + vectors[i].1) as usize);
                for r in 0..BLOCK {
                    let (to, from) = ((p.y + r) * self.w + p.x, (sy + r) * self.w + sx);
                    next.y[to..to + BLOCK].copy_from_slice(&self.shown.y[from..from + BLOCK]);
                    next.u[to..to + BLOCK].copy_from_slice(&self.shown.u[from..from + BLOCK]);
                    next.v[to..to + BLOCK].copy_from_slice(&self.shown.v[from..from + BLOCK]);
                }
            } else if *m == 2 {
                let grab = |plane: &[u8], w: usize, x: usize, y: usize| -> [u8; 64] { std::array::from_fn(|k| plane[(y + k / 8) * w + x + k % 8]) };
                for k in 0..4 {
                    let (x, y) = (p.x + k % 2 * 8, p.y + k / 2 * 8);
                    let back = scan.block(0, &grab(f.y, self.w, x, y), fine(i));
                    for r in 0..8 {
                        next.y[(y + r) * self.w + x..][..8].copy_from_slice(&back[r * 8..r * 8 + 8]);
                    }
                }
                for (c, plane) in [(1, f.u), (2, f.v)] {
                    let back = scan.block(c, &grab(plane, self.w / 2, p.x / 2, p.y / 2), fine(i));
                    let to = if c == 1 { &mut next.u } else { &mut next.v };
                    for r in 0..BLOCK {
                        for x in 0..BLOCK {
                            to[(p.y + r) * self.w + p.x + x] = back[r / 2 * 8 + x / 2];
                        }
                    }
                }
            }
        }
        out.extend(scan.finish());
        self.shown = next;
        self.vectors = vectors;
        self.draw_board(&modes);
        let count = |k: u8| modes.iter().filter(|m| **m == k).count();
        let work = Work { full, sent: count(2), moved: count(1), blocks: modes.len() };
        self.owed = (self.owed + work.board_ms() - self.frame_ms * 0.7).clamp(0.0, 400.0);
        (out, work)
    }

    /// Also keep the exact RGB565 picture the board shows, so tests can compare the two.
    pub fn follow_board(&mut self) {
        self.board = Some(vec![0; self.w * self.h]);
    }

    pub fn board(&self) -> Option<&[u16]> {
        self.board.as_deref()
    }

    fn draw_board(&mut self, modes: &[u8]) {
        let Some(old) = &self.board else { return };
        let mut new = old.clone();
        for (i, m) in modes.iter().enumerate().filter(|m| *m.1 > 0) {
            let (bx, by) = (i % (self.w / BLOCK) * BLOCK, i / (self.w / BLOCK) * BLOCK);
            for y in by..by + BLOCK {
                for x in bx..bx + BLOCK {
                    let at = y * self.w + x;
                    new[at] = if *m == 1 {
                        old[(y as i32 + self.vectors[i].1) as usize * self.w + (x as i32 + self.vectors[i].0) as usize]
                    } else {
                        jpeg::rgb565(self.shown.y[at], self.shown.u[at], self.shown.v[at], x, y)
                    };
                }
            }
        }
        self.board = Some(new);
    }
}

/// IMA ADPCM: 4 bits a sample, and hardly any work for the board. Each record can be played alone.
#[derive(Default)]
pub struct Sound {
    step: [i32; 2],
}

pub const STEPS: [i32; 89] = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209,
    230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749,
    3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
];
const TURN: [i32; 8] = [-1, -1, -1, -1, 2, 4, 6, 8];

impl Sound {
    /// `samples` holds left and right in turn, with an even number of pairs.
    pub fn encode(&mut self, samples: &[i16]) -> Vec<u8> {
        let mut now = [samples.first().copied().unwrap_or(0) as i32, samples.get(1).copied().unwrap_or(0) as i32];
        let mut out = Vec::with_capacity(8 + samples.len() / 2);
        for c in 0..2 {
            out.extend((now[c] as i16).to_le_bytes());
            out.extend([self.step[c] as u8, 0]);
        }
        for pair in samples.chunks_exact(2) {
            let code: [u8; 2] = std::array::from_fn(|c| {
                let step = STEPS[self.step[c] as usize];
                let diff = pair[c] as i32 - now[c];
                let mut left = diff.abs();
                let mut code = 0;
                for (bit, s) in [(4, step), (2, step >> 1), (1, step >> 2)] {
                    if left >= s {
                        code |= bit;
                        left -= s;
                    }
                }
                let code = code | if diff < 0 { 8 } else { 0 };
                now[c] = hear(now[c], &mut self.step[c], code);
                code
            });
            out.push(code[0] | code[1] << 4);
        }
        out
    }
}

fn hear(now: i32, step: &mut i32, code: u8) -> i32 {
    let s = STEPS[*step as usize];
    let mut d = s >> 3;
    if code & 4 != 0 { d += s }
    if code & 2 != 0 { d += s >> 1 }
    if code & 1 != 0 { d += s >> 2 }
    *step = (*step + TURN[code as usize & 7]).clamp(0, 88);
    (if code & 8 != 0 { now - d } else { now + d }).clamp(-32768, 32767)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A textured picture that slides sideways, with a bright square moving over it.
    fn scene(w: usize, h: usize, t: usize) -> Vec<u8> {
        let mut out = vec![128u8; w * h * 3 / 2];
        for y in 0..h {
            for x in 0..w {
                let sx = (x + t * 3) as f32;
                let base = 110.0 + 50.0 * (sx * 0.21).sin() + 40.0 * (y as f32 * 0.17 + sx * 0.05).cos();
                let on = (x + 400 - t * 5) % 400 < 24 && (30..54).contains(&y);
                out[y * w + x] = if on { 240 } else { base as u8 };
            }
        }
        out
    }

    #[test]
    fn a_slide_is_mostly_moved_and_stays_close() {
        let (w, h) = (160, 96);
        let mut e = Encoder::new(w, h, 66.0, Quality::Balanced);
        let mut total = Work::default();
        for t in 0..30 {
            let data = scene(w, h, t);
            let f = Yuv::new(&data, w, h);
            let (out, work) = e.frame(&f, false);
            assert!(out.len() < MAX_RECORD && work.full == (t == 0));
            total.moved += work.moved;
            total.sent += work.sent;
            let err = f.y.iter().zip(&e.shown.y).map(|(a, b)| (*a as f64 - *b as f64).powi(2)).sum::<f64>() / (w * h) as f64;
            assert!(err < 25.0, "frame {t}: {err}");
        }
        assert!(total.moved > total.sent, "{total:?}");
    }

    #[test]
    fn smooth_things_that_move_stay_smooth() {
        // Soft shapes drifting in the wind, like sand or clouds. Each block must follow, or it stands out as a square.
        let (w, h) = (64, 64);
        let mut e = Encoder::new(w, h, 66.0, Quality::Balanced);
        for t in 0..60 {
            let at = |i: usize| 170.0 + 6.0 * ((i % w) as f32 * 0.09 + t as f32 * 0.13).sin() * ((i / w) as f32 * 0.07).cos();
            let y: Vec<u8> = (0..w * h).map(|i| at(i).round() as u8).collect();
            let grey = vec![128u8; w * h / 4];
            e.frame(&Yuv { y: &y, u: &grey, v: &grey }, t == 0);
            for b in 0..16 {
                let off = (0..256).map(|i| { let at = (b / 4 * 16 + i / 16) * w + b % 4 * 16 + i % 16; e.shown.y[at] as f32 - y[at] as f32 }).sum::<f32>() / 256.0;
                assert!(off.abs() < 1.3, "picture {t}, block {b}: {off}");
            }
        }
    }
    #[test]
    fn dark_scenes_keep_up_and_match_their_neighbours() {
        // A dark wall that slowly changes brightness and colour. Every block must follow, and none may stand out.
        let (w, h) = (64, 64);
        let mut e = Encoder::new(w, h, 66.0, Quality::Balanced);
        for t in 0..60 {
            let y: Vec<u8> = (0..w * h).map(|i| (12 + (i % w + i / w * 2) / 32 + t / 12) as u8).collect();
            let (u, v) = (vec![(124 + t / 15) as u8; w * h / 4], vec![(133 - t / 15) as u8; w * h / 4]);
            e.frame(&Yuv { y: &y, u: &u, v: &v }, t == 0);
            for b in 0..16 {
                let off = |plane: &[u8], want: &dyn Fn(usize) -> f32| (0..256).map(|i| { let at = (b / 4 * 16 + i / 16) * w + b % 4 * 16 + i % 16; plane[at] as f32 - want(at) }).sum::<f32>() / 256.0;
                assert!(off(&e.shown.y, &|i| y[i] as f32).abs() < 0.8 && off(&e.shown.u, &|_| u[0] as f32).abs() < 0.8 && off(&e.shown.v, &|_| v[0] as f32).abs() < 0.8, "picture {t}, block {b}");
            }
        }
    }
    #[test]
    fn a_still_picture_costs_almost_nothing() {
        let data = scene(320, 176, 0);
        let mut e = Encoder::new(320, 176, 66.0, Quality::Balanced);
        e.frame(&Yuv::new(&data, 320, 176), true);
        let (out, work) = e.frame(&Yuv::new(&data, 320, 176), false);
        assert!(work.sent == 0 && out.len() <= 55, "{}", out.len());
    }

    #[test]
    fn sound_stays_close() {
        let s: Vec<i16> = (0..SAMPLES * 4).flat_map(|i| { let v = ((i as f32 * 0.07).sin() * 9000.0) as i16; [v, v / 2] }).collect();
        let mut enc = Sound::default();
        let mut err = 0f64;
        for (n, part) in s.chunks(SAMPLES * 2).enumerate() {
            let d = enc.encode(part);
            assert_eq!(d.len(), 8 + SAMPLES);
            let (mut now, mut step) = (i16::from_le_bytes([d[0], d[1]]) as i32, d[2] as i32);
            for (b, real) in d[8..].iter().zip(part.chunks(2)) {
                now = hear(now, &mut step, b & 15);
                if n > 0 { err += (now as f64 - real[0] as f64).powi(2) }
            }
        }
        assert!((err / (SAMPLES * 3) as f64).sqrt() < 250.0);
    }
}
