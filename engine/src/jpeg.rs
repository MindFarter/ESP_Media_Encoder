//! Just enough baseline JPEG for the film format: 16 x 16 blocks with half size colour.
//! The unpacking half uses the same whole-number sums as player/lvv_decoder.c, so both give the same pixels.

/// Order in which JPEG stores the 64 numbers of a block.
pub const ZIGZAG: [usize; 64] = [
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
];

/// The example tables from the JPEG standard, in normal order.
const LIGHT: [u32; 64] = [
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109,
    103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
];
const COLOUR: [u32; 64] = [
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
];
const DC_LIGHT: [u8; 16] = [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0];
const DC_COLOUR: [u8; 16] = [0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0];
const AC_LIGHT: [u8; 16] = [0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d];
const AC_LIGHT_VALUES: [u8; 162] = [
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42,
    0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35,
    0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67,
    0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
];
const AC_COLOUR: [u8; 16] = [0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77];
const AC_COLOUR_VALUES: [u8; 162] = [
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1,
    0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a,
    0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66,
    0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
];
const DC_VALUES: [u8; 12] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11];

/// Biggest step for a block's average and its slopes. In the dark, bigger steps show as squares of slightly different colour.
const FINE: u16 = 2;

pub struct Tables {
    /// Brightness then colour, in normal order.
    quant: [[u16; 64]; 2],
    /// The bigger steps that bright blocks keep to, as they do not need the fine ones.
    coarse: [[u16; 64]; 2],
    /// For each symbol: its code and how many bits it has. DC then AC, brightness then colour.
    codes: [[(u16, u8); 256]; 4],
}

const HUFFMAN: [(&[u8; 16], &[u8]); 4] =
    [(&DC_LIGHT, &DC_VALUES), (&AC_LIGHT, &AC_LIGHT_VALUES), (&DC_COLOUR, &DC_VALUES), (&AC_COLOUR, &AC_COLOUR_VALUES)];

impl Tables {
    /// `quality` runs from 1 to 100, as in most picture programs.
    pub fn new(quality: u32) -> Self {
        let q = quality.clamp(1, 100);
        let scale = if q < 50 { 5000 / q } else { 200 - q * 2 };
        let mut quant = [LIGHT, COLOUR].map(|t| t.map(|v| ((v * scale + 50) / 100).clamp(1, 255) as u16));
        let coarse = quant;
        for t in &mut quant {
            for i in [0, 1, 8] {
                t[i] = t[i].min(FINE);
            }
        }
        let codes = HUFFMAN.map(|(counts, values)| {
            let mut out = [(0, 0); 256];
            let (mut code, mut at) = (0u16, 0);
            for (len, n) in counts.iter().enumerate() {
                for _ in 0..*n {
                    out[values[at] as usize] = (code, len as u8 + 1);
                    code = code.wrapping_add(1);
                    at += 1;
                }
                code <<= 1;
            }
            out
        });
        Tables { quant, coarse, codes }
    }

    /// Two quantisers in zigzag order, then four Huffman tables as 16 counts and their values.
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out: Vec<u8> = self.quant.iter().flat_map(|t| ZIGZAG.map(|z| t[z] as u8)).collect();
        for (counts, values) in HUFFMAN {
            out.extend(counts);
            out.extend(values);
        }
        out
    }

    /// A complete JPEG file from one scan, for any ordinary picture program.
    pub fn file(&self, scan: &[u8], blocks: usize) -> Vec<u8> {
        let mut out = vec![0xff, 0xd8];
        for (i, t) in self.quant.iter().enumerate() {
            out.extend([0xff, 0xdb, 0, 67, i as u8]);
            out.extend(ZIGZAG.map(|z| t[z] as u8));
        }
        let w = (blocks * 16) as u16;
        out.extend([0xff, 0xc0, 0, 17, 8, 0, 16, (w >> 8) as u8, w as u8, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1]);
        for ((counts, values), id) in HUFFMAN.iter().zip([0x00, 0x10, 0x01, 0x11]) {
            out.extend([0xff, 0xc4, 0, (19 + values.len()) as u8, id]);
            out.extend(*counts);
            out.extend(*values);
        }
        out.extend([0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0]);
        out.extend(scan);
        out.extend([0xff, 0xd9]);
        out
    }
}

/// Writes blocks one after another, as the data part of a JPEG.
pub struct Scan<'a> {
    t: &'a Tables,
    out: Vec<u8>,
    bits: u32,
    have: u32,
    last: [i32; 3],
    cos: [[f32; 8]; 8],
}

impl<'a> Scan<'a> {
    pub fn new(t: &'a Tables) -> Self {
        let cos = std::array::from_fn(|u| std::array::from_fn(|x| {
            let c = if u == 0 { 0.125f32.sqrt() } else { 0.5 };
            c * ((2 * x + 1) as f32 * u as f32 * std::f32::consts::PI / 16.0).cos()
        }));
        Scan { t, out: vec![], bits: 0, have: 0, last: [0; 3], cos }
    }

    fn put(&mut self, code: u32, len: u32) {
        self.bits = self.bits << len | code;
        self.have += len;
        while self.have >= 8 {
            self.have -= 8;
            let b = (self.bits >> self.have) as u8;
            self.out.push(b);
            if b == 0xff {
                self.out.push(0);
            }
        }
        self.bits &= (1 << self.have) - 1;
    }

    fn symbol(&mut self, table: usize, s: u8) {
        let (code, len) = self.t.codes[table][s as usize];
        self.put(code as u32, len as u32);
    }

    /// `v` in the JPEG way: its size in bits is in the symbol, then the bits themselves.
    fn number(&mut self, v: i32, size: u32) {
        self.put((if v < 0 { v - 1 } else { v }) as u32 & ((1 << size) - 1), size);
    }

    /// Stores one 8 x 8 block of part 0, 1 or 2, and gives back what the board will see. `fine` is for dark blocks.
    pub fn block(&mut self, part: usize, px: &[u8; 64], fine: bool) -> [u8; 64] {
        let kind = (part > 0) as usize;
        let mut mid = [0f32; 64];
        for y in 0..8 {
            for u in 0..8 {
                mid[y * 8 + u] = (0..8).map(|x| (px[y * 8 + x] as f32 - 128.0) * self.cos[u][x]).sum();
            }
        }
        let q = &self.t.quant[kind];
        let mut coef = [0i32; 64];
        for v in 0..8 {
            for u in 0..8 {
                let s: f32 = (0..8).map(|y| mid[y * 8 + u] * self.cos[v][y]).sum();
                let c = self.t.coarse[kind][v * 8 + u] as f32;
                let s = if fine { s } else { (s / c).round() * c };
                coef[v * 8 + u] = ((s / q[v * 8 + u] as f32).round() as i32).clamp(-1023, 1023);
            }
        }
        let size = |v: i32| 32 - v.unsigned_abs().leading_zeros();
        let diff = coef[0] - self.last[part];
        self.last[part] = coef[0];
        self.symbol(kind * 2, size(diff) as u8);
        self.number(diff, size(diff));
        let mut zeros = 0;
        for z in &ZIGZAG[1..] {
            let v = coef[*z];
            if v == 0 {
                zeros += 1;
                continue;
            }
            while zeros > 15 {
                self.symbol(kind * 2 + 1, 0xf0);
                zeros -= 16;
            }
            self.symbol(kind * 2 + 1, (zeros << 4 | size(v)) as u8);
            self.number(v, size(v));
            zeros = 0;
        }
        if zeros > 0 {
            self.symbol(kind * 2 + 1, 0);
        }
        let mut full = [0i32; 64];
        (0..64).for_each(|i| full[i] = coef[i] * q[i] as i32);
        unpack(&full)
    }

    pub fn finish(mut self) -> Vec<u8> {
        if self.have > 0 {
            let n = 8 - self.have;
            self.put((1 << n) - 1, n);
        }
        self.out
    }
}

/// The usual whole-number inverse DCT (Loeffler, Ligtenberg and Moschytz). Wraps on nonsense input, as the C does.
fn line(s: [i32; 8]) -> ([i32; 4], [i32; 4]) {
    let m = |a: i32, b: i32| a.wrapping_mul(b);
    let a = |a: i32, b: i32| a.wrapping_add(b);
    let p1 = m(a(s[2], s[6]), 2217);
    let (t2, t3) = (a(p1, m(s[6], -7567)), a(p1, m(s[2], 3135)));
    let (t0, t1) = (m(a(s[0], s[4]), 4096), m(a(s[0], -s[4]), 4096));
    let even = [a(t0, t3), a(t1, t2), a(t1, -t2), a(t0, t3.wrapping_neg())];
    let (p3, p4, p1, p2) = (a(s[7], s[3]), a(s[5], s[1]), a(s[7], s[1]), a(s[5], s[3]));
    let p5 = m(a(p3, p4), 4816);
    let (p1, p2) = (a(p5, m(p1, -3685)), a(p5, m(p2, -10497)));
    let (p3, p4) = (m(p3, -8034), m(p4, -1597));
    let odd = [
        a(a(m(s[1], 6149), p1), p4), a(a(m(s[3], 12586), p2), p3), a(a(m(s[5], 8410), p2), p4), a(a(m(s[7], 1223), p1), p3),
    ];
    (even, odd)
}

pub fn unpack(c: &[i32; 64]) -> [u8; 64] {
    let mut mid = [0i32; 64];
    for x in 0..8 {
        let (e, o) = line(std::array::from_fn(|y| c[y * 8 + x]));
        for i in 0..4 {
            mid[i * 8 + x] = e[i].wrapping_add(o[i]).wrapping_add(512) >> 10;
            mid[(7 - i) * 8 + x] = e[i].wrapping_sub(o[i]).wrapping_add(512) >> 10;
        }
    }
    let mut out = [0u8; 64];
    let round = 65536 + (128 << 17);
    for y in 0..8 {
        let (e, o) = line(std::array::from_fn(|x| mid[y * 8 + x]));
        for i in 0..4 {
            out[y * 8 + i] = (e[i].wrapping_add(o[i]).wrapping_add(round) >> 17).clamp(0, 255) as u8;
            out[y * 8 + 7 - i] = (e[i].wrapping_sub(o[i]).wrapping_add(round) >> 17).clamp(0, 255) as u8;
        }
    }
    out
}

/// One pixel as the board stores it. The small pattern hides the steps between RGB565 colours.
pub fn rgb565(y: u8, u: u8, v: u8, px: usize, py: usize) -> u16 {
    const PATTERN: [i32; 16] = [0, 4, 1, 5, 6, 2, 7, 3, 1, 5, 0, 4, 7, 3, 6, 2];
    let (y, u, v, d) = (y as i32, u as i32 - 128, v as i32 - 128, PATTERN[(py & 3) * 4 + (px & 3)]);
    let r = (y + ((v * 359) >> 8) + d).clamp(0, 255) >> 3;
    let g = (y - ((u * 88 + v * 183) >> 8) + (d >> 1)).clamp(0, 255) >> 2;
    let b = (y + ((u * 454) >> 8) + d).clamp(0, 255) >> 3;
    (r << 11 | g << 5 | b) as u16
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn other_programs_read_our_blocks() {
        for quality in [20, 60, 95] {
            let t = Tables::new(quality);
            let mut s = Scan::new(&t);
            let mut want = Vec::new();
            for b in 0..5usize {
                let px = |k: usize| -> [u8; 64] { std::array::from_fn(|i| ((i * 7 + b * 31 + k * 13 + i / 8 * k * 5) % 256) as u8) };
                (0..4).for_each(|k| want.push(s.block(0, &px(k), true)));
                s.block(1, &[100 + b as u8 * 9; 64], true);
                s.block(2, &[150 - b as u8 * 6; 64], true);
            }
            let file = t.file(&s.finish(), 5);
            let img = image::load_from_memory(&file).unwrap().into_luma8();
            assert_eq!((img.width(), img.height()), (80, 16));
            // Converting to RGB and back costs a little, so compare on average.
            let mut off = 0f64;
            for (n, w) in want.iter().enumerate() {
                for i in 0..64 {
                    let (x, y) = (n / 4 * 16 + n % 4 % 2 * 8 + i % 8, n % 4 / 2 * 8 + i / 8);
                    off += (img.get_pixel(x as u32, y as u32)[0] as f64 - w[i] as f64).abs();
                }
            }
            assert!(off / (want.len() * 64) as f64 <= 8.0, "{}", off / (want.len() * 64) as f64);
        }
    }

    #[test]
    fn a_flat_block_comes_back_exactly() {
        let t = Tables::new(90);
        for v in [0, 1, 77, 128, 254, 255] {
            let got = Scan::new(&t).block(0, &[v; 64], true);
            assert!(got.iter().all(|g| g.abs_diff(v) <= 2), "{v} {got:?}");
        }
    }
}
