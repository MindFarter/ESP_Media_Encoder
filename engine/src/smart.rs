//! Compression 2, "smart". Each pixel is guessed from its neighbours and from the previous frame,
//! and an arithmetic coder stores only how wrong the guesses were. It learns as it goes, so the
//! encoder and the player must make exactly the same guesses. See docs/FORMAT.md.

use crate::codec::{Clip, REACH};

/// How far a chance moves towards the last answer, out of 256. Fast at first, then steadier.
const PACE: [u32; 16] = [160, 98, 71, 56, 46, 39, 34, 30, 27, 24, 22, 20, 19, 18, 16, 8];
const EVEN: u16 = 2048 << 4;
const GROUPS: usize = 16;

/// A chance out of 4096 in the top 12 bits, and how often it has been used in the low 4.
fn learn(p: &mut u16, bit: bool) {
    let (mut q, n) = (*p as u32 >> 4, *p as usize & 15);
    if bit { q += (4096 - q) * PACE[n] >> 8 } else { q -= q * PACE[n] >> 8 }
    *p = (q.clamp(16, 4080) << 4) as u16 | (n + 1).min(15) as u16;
}

struct Writer {
    out: Vec<u8>,
    low: u32,
    range: u32,
}

impl Writer {
    fn add(&mut self, v: u32) {
        let (low, carry) = self.low.overflowing_add(v);
        self.low = low;
        if carry {
            for b in self.out.iter_mut().rev() {
                *b = b.wrapping_add(1);
                if *b != 0 {
                    break;
                }
            }
        }
    }

    fn finish(mut self) -> Vec<u8> {
        // The player reads zeros past the end, so end on a value whose zeros can be left off.
        let top = self.low as u64 + self.range as u64;
        let v = (0..=32).rev().step_by(8).map(|n| (self.low as u64).next_multiple_of(1 << n)).find(|v| *v < top).unwrap();
        self.add((v - self.low as u64) as u32);
        self.out.extend(self.low.to_be_bytes());
        while self.out.last() == Some(&0) {
            self.out.pop();
        }
        self.out
    }
}

struct Reader<'a> {
    from: &'a [u8],
    code: u32,
    range: u32,
}

impl Reader<'_> {
    fn byte(&mut self) -> u32 {
        let (b, rest) = self.from.split_first().map_or((0, &[][..]), |(b, r)| (*b, r));
        self.from = rest;
        b as u32
    }
}

/// Writing and reading share one walk through the pixels, so they cannot drift apart.
trait Coder {
    /// Stores `bit`, or ignores it and gives back the stored one.
    fn bit(&mut self, p: &mut u16, bit: bool) -> bool;
}

impl Coder for Writer {
    fn bit(&mut self, p: &mut u16, bit: bool) -> bool {
        let bound = (self.range >> 12) * (*p as u32 >> 4);
        if bit {
            self.range = bound;
        } else {
            self.add(bound);
            self.range -= bound;
        }
        while self.range < 1 << 24 {
            self.out.push((self.low >> 24) as u8);
            self.low <<= 8;
            self.range <<= 8;
        }
        learn(p, bit);
        bit
    }
}

impl Coder for Reader<'_> {
    fn bit(&mut self, p: &mut u16, _: bool) -> bool {
        let bound = (self.range >> 12) * (*p as u32 >> 4);
        let bit = self.code < bound;
        if bit {
            self.range = bound;
        } else {
            self.code -= bound;
            self.range -= bound;
        }
        while self.range < 1 << 24 {
            self.code = self.code << 8 | self.byte();
            self.range <<= 8;
        }
        learn(p, bit);
        bit
    }
}

/// Everything learned so far.
struct Memory {
    guess: Vec<[u16; 4]>,
    fresh: Vec<u16>,
    still: [u16; 9],
    whole: [u16; 8],
    follow: u16,
    vector: [[u16; 16]; 2],
    hold: u16,
}

fn number(c: &mut impl Coder, tree: &mut [u16], bits: u32, v: usize) -> usize {
    let mut node = 1;
    for b in (0..bits).rev() {
        node = node * 2 + c.bit(&mut tree[node], v >> b & 1 == 1) as usize;
    }
    node - (1 << bits)
}

#[derive(Clone, Copy)]
struct Shape {
    w: usize,
    h: usize,
    tile: usize,
    colours: usize,
    bits: u32,
}

fn at(f: &[u8], s: Shape, x: i32, y: i32) -> u8 {
    if x < 0 || y < 0 || x >= s.w as i32 || y >= s.h as i32 { 0 } else { f[y as usize * s.w + x as usize] }
}

/// Where most of a tile came from: (dx, dy), and whether all of it did.
fn search(new: &[u8], old: &[u8], s: Shape, area: [usize; 4], hint: (i32, i32)) -> ((i32, i32), bool) {
    let [x0, y0, x1, y1] = area;
    let size = ((x1 - x0) * (y1 - y0)) as i32;
    let count = |v: (i32, i32)| -> i32 {
        (y0..y1).map(|y| (x0..x1).filter(|x| new[y * s.w + x] == at(old, s, *x as i32 + v.0, y as i32 + v.1)).count() as i32).sum()
    };
    if count(hint) == size {
        return (hint, true);
    }
    let mut best = (i32::MIN, (0, 0), false);
    for dy in -REACH..=REACH {
        for dx in -REACH..=REACH {
            let n = count((dx, dy));
            let cost = if (dx, dy) == hint { 0 } else if (dx, dy) == (0, 0) { 8 } else { 14 };
            let score = n * 4 + if n == size { 40 } else { 0 } - cost;
            if score > best.0 {
                best = (score, (dx, dy), n == size);
            }
        }
    }
    (best.1, best.2)
}

fn frame<C: Coder>(c: &mut C, m: &mut Memory, new: &mut [u8], old: &[u8], s: Shape, writing: bool) -> bool {
    if c.bit(&mut m.hold, writing && new == old) {
        new.copy_from_slice(old);
        return true;
    }
    let cols = s.w.div_ceil(s.tile);
    let mut above = vec![0usize; cols];
    for y0 in (0..s.h).step_by(s.tile) {
        let y1 = (y0 + s.tile).min(s.h);
        let (mut left, mut hint) = (0usize, (0, 0));
        for tx in 0..cols {
            let (x0, x1) = (tx * s.tile, ((tx + 1) * s.tile).min(s.w));
            let same = writing && (y0..y1).all(|y| new[y * s.w + x0..y * s.w + x1] == old[y * s.w + x0..y * s.w + x1]);
            let up = above[tx];
            if c.bit(&mut m.still[left + 3 * up], same) {
                for y in y0..y1 {
                    new[y * s.w + x0..y * s.w + x1].copy_from_slice(&old[y * s.w + x0..y * s.w + x1]);
                }
                (left, above[tx], hint) = (2, 2, (0, 0));
                continue;
            }
            let (mut v, mut whole) = if writing { search(new, old, s, [x0, y0, x1, y1], hint) } else { (hint, false) };
            let follow = c.bit(&mut m.follow, v == hint);
            if follow {
                v = hint;
            } else {
                v.0 = number(c, &mut m.vector[0], 4, (v.0 + REACH) as usize) as i32 - REACH;
                v.1 = number(c, &mut m.vector[1], 4, (v.1 + REACH) as usize) as i32 - REACH;
                if v.0 > REACH || v.1 > REACH {
                    return false;
                }
            }
            whole = c.bit(&mut m.whole[(left == 1) as usize | ((up == 1) as usize) << 1 | (follow as usize) << 2], whole);
            hint = v;
            left = whole as usize;
            above[tx] = left;
            for y in y0..y1 {
                for x in x0..x1 {
                    let (xi, yi) = (x as i32, y as i32);
                    let was = |dx: i32, dy: i32| at(old, s, xi + v.0 + dx, yi + v.1 + dy);
                    let mid = was(0, 0);
                    if whole {
                        new[y * s.w + x] = mid;
                        continue;
                    }
                    let (l, u, ul) = (at(new, s, xi - 1, yi), at(new, s, xi, yi - 1), at(new, s, xi - 1, yi - 1));
                    let around = [l == was(-1, 0), u == was(0, -1), ul == was(-1, -1), l == u, mid == l, mid == u, u == ul, l == ul, was(1, 0) == mid, was(0, 1) == mid];
                    let ctx = around.iter().enumerate().fold(0, |a, (i, b)| a | (*b as usize) << i);
                    let real = new[y * s.w + x];
                    let tries = [mid, l, u, ul];
                    let hit = (0..4).find(|i| !tries[..*i].contains(&tries[*i]) && c.bit(&mut m.guess[ctx][*i], tries[*i] == real));
                    new[y * s.w + x] = match hit {
                        Some(i) => tries[i],
                        None => {
                            let group = (l as usize + u as usize + mid as usize) * GROUPS / (3 * s.colours);
                            number(c, &mut m.fresh[group << s.bits..], s.bits, real as usize).min(s.colours - 1) as u8 // only a damaged file goes over
                        }
                    };
                }
            }
        }
    }
    true
}

fn start(w: usize, h: usize, tile: usize, colours: usize) -> (Shape, Memory) {
    let bits = colours.next_power_of_two().trailing_zeros();
    let m = Memory {
        guess: vec![[EVEN; 4]; 1024], fresh: vec![EVEN; GROUPS << bits], still: [EVEN; 9], whole: [EVEN; 8],
        follow: EVEN, vector: [[EVEN; 16]; 2], hold: EVEN,
    };
    (Shape { w, h, tile, colours, bits }, m)
}

pub fn encode(clip: &Clip, tile: usize) -> Vec<u8> {
    let (s, mut m) = start(clip.w, clip.h, tile, clip.palette.len());
    let mut c = Writer { out: vec![], low: 0, range: u32::MAX };
    let blank = vec![0; clip.w * clip.h];
    for (i, f) in clip.frames.iter().enumerate() {
        let old = if i == 0 { &blank } else { &clip.frames[i - 1] };
        frame(&mut c, &mut m, &mut f.clone(), old, s, true);
    }
    c.finish()
}

/// Always gives back frames of the right size, using only colours that exist, or None if the data is damaged.
pub fn decode(data: &[u8], w: usize, h: usize, tile: usize, colours: usize, count: usize) -> Option<Vec<Vec<u8>>> {
    let (s, mut m) = start(w, h, tile, colours);
    let mut c = Reader { from: data, code: 0, range: u32::MAX };
    for _ in 0..4 {
        c.code = c.code << 8 | c.byte();
    }
    let mut old = vec![0; w * h];
    (0..count).map(|_| {
        let mut new = vec![0; w * h];
        if !frame(&mut c, &mut m, &mut new, &old, s, false) {
            return None;
        }
        old.clone_from(&new);
        Some(new)
    }).collect()
}

/// Bytes of learned memory the player keeps for one animation.
pub fn memory(colours: usize) -> usize {
    2 * (4147 + GROUPS * colours.next_power_of_two())
}
