//! Everything between "here are some pictures" and "here is the finished .lva and what to watch out for".

use crate::codec::{self, Clip, Effort};
use crate::motion::{animate, Motion};
use crate::picture::{subject_area, Area, Picture};
use crate::{palette, Result};
use serde::{Deserialize, Serialize};

pub const ICON_MIN: usize = 10;
pub const ICON_MAX: usize = 50;
pub const MAX_FRAMES: usize = 600;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Board {
    pub name: String,
    pub w: usize,
    pub h: usize,
    pub flash_mb: usize,
    pub psram_mb: usize,
}

pub fn boards() -> Vec<Board> {
    serde_json::from_str(include_str!("../boards.json")).expect("boards.json is valid")
}

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Repeat {
    Loop,
    /// Forwards, then backwards, for ever.
    Bounce,
    Once,
}

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Background {
    Keep,
    Auto,
    Pick,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct Settings {
    pub w: usize,
    pub h: usize,
    pub fps: u32,
    pub colours: usize,
    /// Seconds into the source, and how much of it to use.
    pub start: f32,
    pub seconds: f32,
    pub repeat: Repeat,
    pub background: Background,
    pub back_colour: [u8; 3],
    pub strength: u8,
    /// Only remove background that touches the edge of the picture.
    pub outside: bool,
    /// Zoom in on the subject once the background has gone.
    pub trim: bool,
    pub crop: Option<Area>,
    /// Fill the whole size and cut off the overlap, instead of fitting inside it.
    pub fill: bool,
    /// Keep hard pixel edges, for pixel art.
    pub crisp: bool,
    /// Put see-through parts on this colour.
    pub onto: Option<[u8; 3]>,
    pub motion: Motion,
    pub amount: f32,
    /// How hard to clean up video noise, 0 to 20.
    pub clean: f32,
    /// Cut one picture into this many columns and rows of frames.
    pub sheet: Option<[usize; 2]>,
    pub effort: Effort,
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            w: 50, h: 50, fps: 12, colours: 16, start: 0.0, seconds: 2.0, repeat: Repeat::Loop,
            background: Background::Auto, back_colour: [0, 200, 0], strength: 30, outside: false, trim: true,
            crop: None, fill: false, crisp: false, onto: None, motion: Motion::None, amount: 0.5, clean: 4.0, sheet: None, effort: Effort::Smallest,
        }
    }
}

impl Settings {
    pub fn is_icon(&self) -> bool {
        self.w <= ICON_MAX && self.h <= ICON_MAX
    }

    pub fn check(&self) -> Result<()> {
        if self.w < ICON_MIN || self.h < ICON_MIN || self.w > codec::MAX_SIDE || self.h > codec::MAX_SIDE {
            return Err(format!("The size must be between {ICON_MIN} and {} pixels each way.", codec::MAX_SIDE));
        }
        if !(1..=30).contains(&self.fps) {
            return Err("The speed must be between 1 and 30 frames a second.".into());
        }
        if !(self.start >= 0.0 && self.seconds > 0.0 && self.seconds <= 30.0) {
            return Err("The length must be more than 0 and up to 30 seconds.".into());
        }
        if self.sheet.is_some_and(|[c, r]| c == 0 || r == 0 || c * r > MAX_FRAMES) {
            return Err(format!("A spritesheet needs 1 to {MAX_FRAMES} frames."));
        }
        Ok(())
    }

    pub fn frame_count(&self) -> usize {
        ((self.seconds * self.fps as f32).round() as usize).clamp(1, MAX_FRAMES)
    }
}

/// Picks frames at a steady speed from pictures that each have their own time on screen.
pub fn resample(source: &[(Picture, u32)], s: &Settings) -> Vec<Picture> {
    let step = 1000.0 / s.fps as f64;
    let total: u64 = source.iter().map(|f| f.1 as u64).sum();
    let start = s.start as f64 * 1000.0;
    let end = (start + s.seconds as f64 * 1000.0).min(total as f64);
    let mut ends = Vec::with_capacity(source.len());
    source.iter().fold(0u64, |t, f| { ends.push(t + f.1 as u64); t + f.1 as u64 });
    let count = (((end - start) / step).round() as usize).clamp(1, MAX_FRAMES);
    (0..count).map(|i| {
        let t = start + (i as f64 + 0.5) * step;
        let at = ends.partition_point(|e| *e as f64 <= t).min(source.len() - 1);
        source[at].0.clone()
    }).collect()
}

pub fn cut_sheet(p: &Picture, [cols, rows]: [usize; 2]) -> Result<Vec<Picture>> {
    let (w, h) = (p.w / cols, p.h / rows);
    if w == 0 || h == 0 {
        return Err("That spritesheet has more columns or rows than pixels.".into());
    }
    let mut cells: Vec<_> = (0..cols * rows).map(|i| p.crop([i % cols * w, i / cols * h, w, h])).collect();
    // Sheets are often padded with empty cells at the end.
    while cells.len() > 1 && cells.last().unwrap().px.chunks_exact(4).all(|c| c[3] == 0) {
        cells.pop();
    }
    Ok(cells)
}

#[derive(Clone, Debug, Serialize)]
pub struct Warning {
    /// "amber" or "red"
    pub level: &'static str,
    pub text: String,
}

#[derive(Clone, Debug, Serialize)]
pub struct Report {
    pub bytes: usize,
    pub ram: usize,
    pub w: usize,
    pub h: usize,
    pub frames: usize,
    pub frame_ms: u16,
    pub looped: bool,
    pub colours: usize,
    /// 1 is DEFLATE, 2 is smart.
    pub method: u8,
    /// Rough time an ESP32-S3 needs to unpack the busiest change, in milliseconds.
    pub busiest_ms: usize,
    /// What LCD Wizard's spritesheet storage would use for the same frames, storing repeated ones once.
    pub sheet_bytes: usize,
    pub warnings: Vec<Warning>,
}

/// Frames must already be at `s.fps`. Returns the file and its report.
pub fn build(mut frames: Vec<Picture>, s: &Settings, board: &Board) -> Result<(Vec<u8>, Report)> {
    s.check()?;
    if frames.is_empty() {
        return Err("There are no frames in that part of the clip.".into());
    }
    if let Some(area) = s.crop {
        frames.iter_mut().for_each(|f| *f = f.crop(area));
    }
    let already_clear = frames.iter().any(Picture::has_clear);
    if s.background != Background::Keep && !(already_clear && s.background == Background::Auto) {
        let back = if s.background == Background::Pick { s.back_colour } else { frames[0].corner_colour() };
        frames.iter_mut().for_each(|f| f.remove_background(back, s.strength, s.outside));
    }
    if frames.len() == 1 && s.motion != Motion::None {
        // Trim first, so the movement is measured against the drawing and not the paper around it.
        if s.trim {
            if let Some(a) = subject_area(&frames) {
                frames[0] = frames[0].crop(a);
            }
        }
        let side = |v: usize| v + v / 2;
        let still = roomy(&frames[0], side(frames[0].w), side(frames[0].h));
        let still = still.fit(still.w.min(s.w * 4), still.h.min(s.h * 4), false, s.crisp);
        frames = animate(&still, s.motion, s.frame_count(), s.amount);
    }
    let sees_through = frames.iter().any(Picture::has_clear);
    if s.trim && sees_through && s.motion != Motion::Slide {
        let area = subject_area(&frames).ok_or("Nothing is left after removing the background. Lower the strength, or pick the colour yourself.")?;
        frames.iter_mut().for_each(|f| *f = f.crop(area));
    }
    let mut frames: Vec<Picture> = frames.iter().map(|f| f.fit(s.w, s.h, s.fill, s.crisp)).collect();
    if let Some(back) = s.onto {
        frames.iter_mut().for_each(|f| f.onto(back));
    }
    if frames.iter().all(|f| f.px.chunks_exact(4).all(|p| p[3] == 0)) {
        return Err("Nothing is left after removing the background. Lower the strength, or pick the colour yourself.".into());
    }

    let m = palette::reduce(&frames, s.colours, s.clean);
    let mut shown = m.frames;
    if s.repeat == Repeat::Bounce && shown.len() > 2 {
        let back: Vec<_> = shown[1..shown.len() - 1].iter().rev().cloned().collect();
        shown.extend(back);
    }
    let clip = Clip {
        w: s.w, h: s.h, frame_ms: (1000 / s.fps) as u16, looped: s.repeat != Repeat::Once,
        palette: m.palette, frames: shown,
    };
    let file = codec::encode_best(&clip, s.effort)?;
    let clear = clip.palette[0][3] == 0;
    let changes = clip.frames.windows(2).filter(|f| f[0] != f[1]).count();
    let mut r = Report {
        bytes: file.len(), ram: codec::ram_needed(&file), w: s.w, h: s.h, frames: clip.frames.len(),
        frame_ms: clip.frame_ms, looped: clip.looped, colours: clip.palette.len(), method: codec::method(&file), busiest_ms: busiest_ms(&clip, codec::method(&file)),
        sheet_bytes: s.w * s.h * (changes + 1) * if clear { 3 } else { 2 }, warnings: vec![],
    };
    // Repeated frames cost one byte, so only real changes make a slower speed worth suggesting.
    let busy = changes as f32 * 1000.0 / (clip.frames.len() as f32 * clip.frame_ms as f32) > 8.0;
    r.warnings = warnings(&r, s, board, m.error, busy);
    Ok((file, r))
}

/// Counts the 8 x 8 tiles that change. The cost of each pixel was counted on a simulated ESP32-S3
/// (260 instructions for smart, 80 for DEFLATE), allowing 1.4 clock ticks for each at 240 MHz.
fn busiest_ms(c: &Clip, method: u8) -> usize {
    let most = c.frames.windows(2).map(|f| {
        (0..c.h).step_by(8).flat_map(|y| (0..c.w).step_by(8).map(move |x| (x, y))).map(|(x, y)| {
            let (x1, y1) = ((x + 8).min(c.w), (y + 8).min(c.h));
            let same = (y..y1).all(|r| f[0][r * c.w + x..r * c.w + x1] == f[1][r * c.w + x..r * c.w + x1]);
            if same { 0 } else { (x1 - x) * (y1 - y) }
        }).sum::<usize>()
    }).max().unwrap_or(0);
    let micros = if method == 2 { 1.5 } else { 0.45 };
    (most as f32 * micros / 1000.0).ceil() as usize
}

fn roomy(p: &Picture, w: usize, h: usize) -> Picture {
    let mut out = Picture::blank(w, h);
    let (x, y) = ((w - p.w) / 2, (h - p.h) / 2);
    for r in 0..p.h {
        out.px[((y + r) * w + x) * 4..][..p.w * 4].copy_from_slice(&p.px[r * p.w * 4..][..p.w * 4]);
    }
    out
}

fn warnings(r: &Report, s: &Settings, b: &Board, error: f32, busy: bool) -> Vec<Warning> {
    let mut out = Vec::new();
    let mut add = |red: bool, text: String| out.push(Warning { level: if red { "red" } else { "amber" }, text });
    let kb = |v: usize| if v < 10240 { format!("{:.1} KB", v as f32 / 1024.0) } else { format!("{:.0} KB", v as f32 / 1024.0) };
    let (amber, red) = if s.is_icon() { (4 << 10, 10 << 10) } else { (200 << 10, 500 << 10) };
    if r.bytes > amber {
        let mut fixes = Vec::new();
        if s.colours > 16 { fixes.push(format!("{} colours", s.colours / 2)); }
        if busy && s.fps > 8 { fixes.push(format!("{} frames a second", (s.fps * 2 / 3).max(8))); }
        if r.frames > 12 { fixes.push("a shorter clip".into()); }
        fixes.push("a smaller size".into());
        add(r.bytes > red, format!("This is {}, which is {} for {}. Try {}.", kb(r.bytes), if r.bytes > red { "very large" } else { "large" },
            if s.is_icon() { "an icon" } else { "a clip" }, fixes.join(", or ")));
    }
    if s.w > b.w || s.h > b.h {
        add(true, format!("{} x {} does not fit the {} x {} screen on this board.", s.w, s.h, b.w, b.h));
    }
    let flash = b.flash_mb << 20;
    if r.bytes > flash / 20 {
        add(r.bytes > flash / 5, format!("It uses {}% of the board's {} MB flash, and your design needs room there too.", r.bytes * 100 / flash.max(1), b.flash_mb));
    }
    // Without PSRAM a board has roughly 100 to 200 KB free once LVGL is running.
    let (some, most) = if b.psram_mb > 0 { ((b.psram_mb << 20) / 4, (b.psram_mb << 20) * 3 / 4) } else { (50 << 10, 110 << 10) };
    if r.ram > some {
        add(r.ram > most, format!("Playing it needs {} of memory. {}", kb(r.ram),
            if b.psram_mb > 0 { "That is a big share of this board's PSRAM." } else { "This board has no PSRAM, so use a smaller size." }));
    }
    if r.busiest_ms > r.frame_ms as usize * 4 / 5 {
        add(false, format!("The board may struggle: its busiest frame needs about {} ms to unpack, and each frame lasts {} ms. Try {}.", r.busiest_ms, r.frame_ms,
            if r.method == 2 { "Compression: Easiest for the board, or fewer frames a second" } else { "fewer frames a second, or a smaller size" }));
    }
    let seconds = r.frames as f32 * r.frame_ms as f32 / 1000.0;
    let longest = if s.is_icon() { 4.0 } else { 10.0 };
    if seconds > longest + 0.05 {
        add(false, format!("It lasts {seconds:.1} seconds. {} work best at {longest} seconds or less.", if s.is_icon() { "Icons" } else { "Clips" }));
    }
    if error > 22.0 {
        add(false, format!("Some colours have changed. This version is for flat 2D artwork; {}.",
            if s.colours < 256 { "more colours may help" } else { "shaded or realistic clips lose detail" }));
    }
    if s.w.min(s.h) < 20 {
        add(false, "Below 20 pixels only simple shapes read well. People and fine detail turn into a blob.".into());
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dot(x: usize) -> Picture {
        let mut p = Picture { w: 120, h: 80, px: [0, 200, 0, 255].repeat(120 * 80) };
        for y in 20..60 {
            for i in x..x + 40 {
                p.px[(y * 120 + i) * 4..][..4].copy_from_slice(&[240, 120, 20, 255]);
            }
        }
        p
    }

    #[test]
    fn green_screen_frames_become_a_clear_icon() {
        let frames = (0..12).map(|i| dot(i * 5)).collect();
        let (file, r) = build(frames, &Settings::default(), &boards()[0]).unwrap();
        let c = codec::decode(&file).unwrap();
        assert_eq!((c.w, c.h, c.frames.len(), c.palette[0]), (50, 50, 12, [0; 4]));
        assert!(r.bytes < 4096 && r.warnings.is_empty(), "{r:?}");
    }

    #[test]
    fn warnings_name_the_problem() {
        let s = Settings { w: 320, h: 240, background: Background::Keep, seconds: 1.0, ..Default::default() };
        let small = Board { name: "x".into(), w: 128, h: 128, flash_mb: 4, psram_mb: 0 };
        let (_, r) = build(vec![dot(0), dot(9)], &s, &small).unwrap();
        let all: String = r.warnings.iter().map(|w| w.text.as_str()).collect();
        assert!(all.contains("does not fit") && all.contains("no PSRAM"), "{all}");
    }

    #[test]
    fn slow_animations_are_pointed_out() {
        let noise = |seed: usize| Picture { w: 200, h: 200, px: (0..40000).flat_map(|i| { let v = ((i * 7919 + seed * 104729) * 31 % 251) as u8; [v, v / 2, 255 - v, 255] }).collect() };
        let s = Settings { w: 200, h: 200, fps: 30, background: Background::Keep, seconds: 1.0, ..Default::default() };
        let (_, r) = build(vec![noise(1), noise(2), noise(3)], &s, &boards()[0]).unwrap();
        assert!(r.busiest_ms > 9 && r.warnings.iter().any(|w| w.text.contains("struggle")) == (r.busiest_ms > 26), "{r:?}");
    }

    #[test]
    fn one_drawing_can_move_and_bounce_back() {
        let s = Settings { motion: Motion::Swing, repeat: Repeat::Bounce, seconds: 1.0, ..Default::default() };
        let (file, _) = build(vec![dot(40)], &s, &boards()[0]).unwrap();
        assert_eq!(codec::decode(&file).unwrap().frames.len(), 22);
    }

    #[test]
    fn gif_timing_is_kept() {
        let src: Vec<_> = [300, 100, 100].iter().enumerate().map(|(i, ms)| (dot(i), *ms)).collect();
        let s = Settings { fps: 10, seconds: 9.0, ..Default::default() };
        let got = resample(&src, &s);
        assert_eq!(got, [dot(0), dot(0), dot(0), dot(1), dot(2)]);
    }
}
