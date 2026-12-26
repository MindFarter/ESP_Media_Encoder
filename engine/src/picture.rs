//! One RGBA picture, and the edits people make to it: remove the background, crop, resize.

use crate::Result;
use image::{imageops::FilterType, ImageBuffer, Rgba};
use std::collections::VecDeque;

#[derive(Clone, Debug, PartialEq)]
pub struct Picture {
    pub w: usize,
    pub h: usize,
    pub px: Vec<u8>,
}

/// x, y, width, height in pixels.
pub type Area = [usize; 4];

impl Picture {
    pub fn blank(w: usize, h: usize) -> Self {
        Picture { w, h, px: vec![0; w * h * 4] }
    }

    pub fn has_clear(&self) -> bool {
        self.px.chunks_exact(4).any(|p| p[3] < 250)
    }

    pub fn crop(&self, [x, y, w, h]: Area) -> Picture {
        let (x, y) = (x.min(self.w - 1), y.min(self.h - 1));
        let (w, h) = (w.clamp(1, self.w - x), h.clamp(1, self.h - y));
        let px = (y..y + h).flat_map(|r| self.px[(r * self.w + x) * 4..(r * self.w + x + w) * 4].to_vec()).collect();
        Picture { w, h, px }
    }

    /// The part that is not see-through.
    fn subject(&self) -> Option<[usize; 4]> {
        let mut b: Option<[usize; 4]> = None;
        for (i, p) in self.px.chunks_exact(4).enumerate() {
            if p[3] > 24 {
                let (x, y) = (i % self.w, i / self.w);
                b = Some(b.map_or([x, y, x, y], |b| [b[0].min(x), b[1].min(y), b[2].max(x), b[3].max(y)]));
            }
        }
        b
    }

    /// Fits the picture inside w x h, keeping its shape and centring it.
    pub fn fit(&self, w: usize, h: usize, fill: bool, crisp: bool) -> Picture {
        let (sx, sy) = (w as f64 / self.w as f64, h as f64 / self.h as f64);
        let s = if fill { sx.max(sy) } else { sx.min(sy) };
        let size = |v: usize| ((v as f64 * s).round() as u32).max(1);
        let (nw, nh) = (size(self.w), size(self.h));
        // Resize with transparency mixed in, or hidden colours bleed into the edges.
        let mixed: Vec<f32> = self.px.chunks_exact(4).flat_map(|p| {
            let a = p[3] as f32 / 255.0;
            [p[0] as f32 / 255.0 * a, p[1] as f32 / 255.0 * a, p[2] as f32 / 255.0 * a, a]
        }).collect();
        let img: ImageBuffer<Rgba<f32>, _> = ImageBuffer::from_raw(self.w as u32, self.h as u32, mixed).unwrap();
        let img = image::imageops::resize(&img, nw, nh, if crisp { FilterType::Nearest } else { FilterType::CatmullRom });
        let mut out = Picture::blank(w, h);
        let (ox, oy) = ((w as i64 - nw as i64) / 2, (h as i64 - nh as i64) / 2);
        for (x, y, p) in img.enumerate_pixels() {
            let (x, y) = (x as i64 + ox, y as i64 + oy);
            if x < 0 || y < 0 || x >= w as i64 || y >= h as i64 {
                continue;
            }
            let a = p[3].clamp(0.0, 1.0);
            let a = if a < 0.04 { 0.0 } else if a > 0.96 { 1.0 } else { a };
            if a > 0.0 {
                let v = |c: f32| (c / p[3] * 255.0).round().clamp(0.0, 255.0) as u8;
                let at = (y as usize * w + x as usize) * 4;
                out.px[at..at + 4].copy_from_slice(&[v(p[0]), v(p[1]), v(p[2]), (a * 255.0).round() as u8]);
            }
        }
        out
    }

    /// Puts the picture on a solid colour, for screens that need no see-through parts.
    pub fn onto(&mut self, back: [u8; 3]) {
        for p in self.px.chunks_exact_mut(4) {
            let a = p[3] as u32;
            (0..3).for_each(|i| p[i] = ((p[i] as u32 * a + back[i] as u32 * (255 - a) + 127) / 255) as u8);
            p[3] = 255;
        }
    }

    /// The colour in the corners, which is nearly always the background.
    pub fn corner_colour(&self) -> [u8; 3] {
        let n = (self.w.min(self.h) / 20).max(1);
        let mut ch: [Vec<u8>; 3] = Default::default();
        for y in (0..n).chain(self.h - n..self.h) {
            for x in (0..n).chain(self.w - n..self.w) {
                (0..3).for_each(|i| ch[i].push(self.px[(y * self.w + x) * 4 + i]));
            }
        }
        ch.map(|mut c| { c.sort_unstable(); c[c.len() / 2] })
    }

    /// Makes the background see-through, with soft edges and no colour halo.
    /// `outside` only removes background joined to the picture's edge, so white eyes survive a white background.
    pub fn remove_background(&mut self, back: [u8; 3], strength: u8, outside: bool) {
        let (w, h) = (self.w, self.h);
        let near = strength as f32;
        let alpha: Vec<f32> = self.px.chunks_exact(4).map(|p| {
            let d = (0..3).map(|i| p[i].abs_diff(back[i])).max().unwrap() as f32;
            ((d - near) / 70.0).clamp(0.0, 1.0)
        }).collect();
        // Spread out from solid background; only pixels right beside it may be part see-through.
        let reach = (w.min(h) / 150).max(2) as u8;
        let mut left = vec![u8::MAX; w * h];
        let mut todo = VecDeque::new();
        for i in 0..w * h {
            let edge = i % w == 0 || i % w == w - 1 || i < w || i >= w * (h - 1);
            if alpha[i] == 0.0 && (edge || !outside) {
                left[i] = 0;
                todo.push_back(i);
            }
        }
        while let Some(i) = todo.pop_front() {
            let (x, y) = (i % w, i / w);
            let sides = [(x > 0, i.wrapping_sub(1)), (x + 1 < w, i + 1), (y > 0, i.wrapping_sub(w)), (y + 1 < h, i + w)];
            for (_, j) in sides.into_iter().filter(|s| s.0) {
                let step = if alpha[j] == 0.0 { 0 } else { left[i] + 1 };
                if alpha[j] < 1.0 && step <= reach && step < left[j] {
                    left[j] = step;
                    todo.push_back(j);
                }
            }
        }
        for (i, p) in self.px.chunks_exact_mut(4).enumerate() {
            if left[i] == u8::MAX {
                continue;
            }
            let a = alpha[i];
            for c in 0..3 {
                p[c] = ((p[c] as f32 - (1.0 - a) * back[c] as f32) / a.max(0.05)).clamp(0.0, 255.0) as u8;
            }
            p[3] = (p[3] as f32 * a) as u8;
        }
    }
}

/// One crop that holds the subject in every frame, with the shape of the target so nothing jumps about.
pub fn subject_area(frames: &[Picture]) -> Option<Area> {
    let b = frames.iter().filter_map(|f| f.subject()).reduce(|a, b| [a[0].min(b[0]), a[1].min(b[1]), a[2].max(b[2]), a[3].max(b[3])])?;
    Some([b[0], b[1], b[2] - b[0] + 1, b[3] - b[1] + 1])
}

/// Reads a still picture, or every frame of a GIF with its time in milliseconds.
pub fn open(data: &[u8]) -> Result<Vec<(Picture, u32)>> {
    use image::{codecs::gif::GifDecoder, AnimationDecoder, ImageFormat, ImageReader, Limits};
    let bad = |e: image::ImageError| format!("could not read the picture: {e}");
    let reader = ImageReader::new(std::io::Cursor::new(data)).with_guessed_format().map_err(|e| e.to_string())?;
    if reader.format() == Some(ImageFormat::Gif) {
        let mut out = Vec::new();
        for f in GifDecoder::new(std::io::Cursor::new(data)).map_err(bad)?.into_frames() {
            let f = f.map_err(bad)?;
            let (n, d) = f.delay().numer_denom_ms();
            let ms = n / d.max(1);
            let b = f.into_buffer();
            out.push((Picture { w: b.width() as usize, h: b.height() as usize, px: b.into_raw() }, if ms < 20 { 100 } else { ms }));
            let bytes = out.len() * out[0].0.px.len();
            if bytes > 1 << 30 {
                return Err("this GIF is too large: shorten it or make it smaller first".into());
            }
        }
        return if out.is_empty() { Err("this GIF has no frames".into()) } else { Ok(out) };
    }
    let mut reader = reader;
    let mut limits = Limits::default();
    limits.max_image_width = Some(16384);
    limits.max_image_height = Some(16384);
    reader.limits(limits);
    let b = reader.decode().map_err(bad)?.into_rgba8();
    Ok(vec![(Picture { w: b.width() as usize, h: b.height() as usize, px: b.into_raw() }, 100)])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ring(back: [u8; 3]) -> Picture {
        let mut p = Picture::blank(40, 40);
        for (i, c) in p.px.chunks_exact_mut(4).enumerate() {
            let r = (((i % 40) as f32 - 20.0).powi(2) + ((i / 40) as f32 - 20.0).powi(2)).sqrt();
            let v = if (6.0..14.0).contains(&r) { [200, 30, 30] } else { back };
            c.copy_from_slice(&[v[0], v[1], v[2], 255]);
        }
        p
    }

    #[test]
    fn background_goes_and_holes_follow_the_setting() {
        for (outside, middle) in [(true, 255), (false, 0)] {
            let mut p = ring([255, 255, 255]);
            assert_eq!(p.corner_colour(), [255, 255, 255]);
            p.remove_background([255, 255, 255], 30, outside);
            let a = |x: usize, y: usize| p.px[(y * 40 + x) * 4 + 3];
            assert_eq!((a(0, 0), a(20, 10), a(20, 20)), (0, 255, middle));
        }
    }

    #[test]
    fn fit_keeps_shape_and_colour() {
        let p = Picture { w: 20, h: 10, px: [200, 30, 30, 255].repeat(200) }.fit(50, 50, false, false);
        assert_eq!(p.px[3], 0);
        assert_eq!(p.px[(25 * 50 + 25) * 4..][..4], [200, 30, 30, 255]);
    }
}
