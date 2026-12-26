//! Reads what people drop in: videos through FFmpeg, and pictures, GIFs and frame sets directly.

use lva_engine::picture::{self, Picture};
use lva_engine::pipeline::{cut_sheet, resample, Settings};
use lva_engine::Result;
use serde::Serialize;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

pub enum Source {
    Video { path: PathBuf, seconds: f32 },
    Gif(Vec<(Picture, u32)>),
    /// Drawn frames, one file each, shown at whatever speed is chosen.
    Frames(Vec<Picture>),
    Still(Picture),
}

#[derive(Serialize)]
pub struct About {
    pub kind: &'static str,
    /// Length in seconds, or 0 when it depends on the chosen speed.
    pub seconds: f32,
    pub frames: usize,
}

const PICTURES: [&str; 6] = ["png", "jpg", "jpeg", "webp", "bmp", "gif"];

/// 2 sorts before 10, as people expect from numbered frames.
fn natural(p: &Path) -> Vec<(u64, String)> {
    let name = p.file_name().unwrap_or_default().to_string_lossy().to_lowercase();
    let mut out = Vec::new();
    let mut rest = name.as_str();
    while !rest.is_empty() {
        let text = rest.find(|c: char| c.is_ascii_digit()).unwrap_or(rest.len());
        let digits = rest[text..].find(|c: char| !c.is_ascii_digit()).map_or(rest.len(), |d| text + d);
        out.push((0, rest[..text].to_string()));
        out.push((rest[text..digits].parse().unwrap_or(0), String::new()));
        rest = &rest[digits..];
    }
    out
}

impl Source {
    pub fn open(paths: &[PathBuf]) -> Result<Source> {
        let is_picture = |p: &PathBuf| p.extension().is_some_and(|e| PICTURES.contains(&e.to_string_lossy().to_lowercase().as_str()));
        match paths {
            [] => Err("No file was given.".into()),
            [one] if !is_picture(one) => Ok(Source::Video { path: one.clone(), seconds: probe(one)? }),
            [one] => {
                let mut f = picture::open(&read(one)?)?;
                Ok(if f.len() > 1 { Source::Gif(f) } else { Source::Still(f.remove(0).0) })
            }
            many if many.iter().all(is_picture) => {
                let mut many = many.to_vec();
                many.sort_by_key(|p| natural(p));
                let mut out: Vec<Picture> = Vec::new();
                for p in &many {
                    let f = picture::open(&read(p)?)?.remove(0).0;
                    if out.first().is_some_and(|o| (o.w, o.h) != (f.w, f.h)) {
                        return Err(format!("{} is a different size from the first frame.", p.file_name().unwrap_or_default().to_string_lossy()));
                    }
                    if (out.len() + 1) * f.px.len() > 1 << 30 {
                        return Err("Those frames are too large all together. Use smaller pictures or fewer of them.".into());
                    }
                    out.push(f);
                }
                Ok(Source::Frames(out))
            }
            _ => Err("Add one video, one GIF, one picture, or a set of picture frames.".into()),
        }
    }

    pub fn about(&self) -> About {
        match self {
            Source::Video { seconds, .. } => About { kind: "video", seconds: *seconds, frames: 0 },
            Source::Gif(f) => About { kind: "gif", seconds: f.iter().map(|f| f.1).sum::<u32>() as f32 / 1000.0, frames: f.len() },
            Source::Frames(f) => About { kind: "frames", seconds: 0.0, frames: f.len() },
            Source::Still(_) => About { kind: "still", seconds: 0.0, frames: 1 },
        }
    }

    /// Frames at the chosen speed and length, before any editing.
    pub fn frames(&self, s: &Settings) -> Result<Vec<Picture>> {
        s.check()?;
        let part = |all: &[Picture]| -> Vec<Picture> {
            let from = ((s.start * s.fps as f32) as usize).min(all.len() - 1);
            all[from..].iter().take(s.frame_count()).cloned().collect()
        };
        match self {
            Source::Video { path, .. } => video(path, s),
            Source::Gif(f) => Ok(resample(f, s)),
            Source::Frames(f) => Ok(part(f)),
            Source::Still(p) => match s.sheet {
                Some(grid) => Ok(part(&cut_sheet(p, grid)?)),
                None => Ok(vec![p.clone()]),
            },
        }
    }

    /// One untouched frame, for choosing the crop and the background colour.
    pub fn glance(&self, at: f32) -> Result<Picture> {
        match self {
            Source::Video { path, seconds } => {
                let s = Settings { start: at.clamp(0.0, (seconds - 0.1).max(0.0)), seconds: 0.2, fps: 10, w: 1024, h: 1024, ..Default::default() };
                video(path, &s)?.into_iter().next().ok_or_else(|| "There is no picture at that time.".into())
            }
            Source::Gif(f) => {
                let mut left = at * 1000.0;
                Ok(f.iter().find(|f| { left -= f.1 as f32; left < 0.0 }).unwrap_or(&f[f.len() - 1]).0.clone())
            }
            Source::Frames(f) => Ok(f[0].clone()),
            Source::Still(p) => Ok(p.clone()),
        }
    }
}

fn read(p: &Path) -> Result<Vec<u8>> {
    std::fs::read(p).map_err(|e| format!("could not open {}: {e}", p.display()))
}

fn missing(e: std::io::Error) -> String {
    if e.kind() == std::io::ErrorKind::NotFound {
        "Videos need FFmpeg, which is not installed. On Ubuntu: sudo apt install ffmpeg. GIFs and pictures work without it.".into()
    } else {
        format!("FFmpeg would not start: {e}")
    }
}

/// `file:` stops FFmpeg from treating a strange file name as an option or a web address.
fn input(p: &Path) -> std::ffi::OsString {
    let mut s = std::ffi::OsString::from("file:");
    s.push(p);
    s
}

fn probe(path: &Path) -> Result<f32> {
    let out = Command::new("ffprobe")
        .args(["-v", "error", "-protocol_whitelist", "file", "-select_streams", "v:0", "-show_entries", "stream=codec_type:format=duration", "-of", "default=nw=1"])
        .arg(input(path)).stdin(Stdio::null()).output().map_err(missing)?;
    let text = String::from_utf8_lossy(&out.stdout);
    if !out.status.success() || !text.contains("codec_type=video") {
        return Err("That file is not a video this app can read.".into());
    }
    Ok(text.lines().find_map(|l| l.strip_prefix("duration=")?.parse().ok()).unwrap_or(10.0))
}

/// The longest side a video is decoded at. Crop settings are measured in these pixels.
pub const WORKING: u32 = 720;

fn video(path: &Path, s: &Settings) -> Result<Vec<Picture>> {
    let filter = format!("fps={},scale='min(iw,{WORKING})':'min(ih,{WORKING})':force_original_aspect_ratio=decrease:flags=area", s.fps);
    let count = s.frame_count();
    let mut child = Command::new("ffmpeg")
        .args(["-v", "error", "-nostdin", "-protocol_whitelist", "file,pipe", "-ss", &s.start.to_string(), "-t", &(s.seconds + 0.5).to_string(), "-i"])
        .arg(input(path))
        .args(["-an", "-sn", "-vf", &filter, "-frames:v", &count.to_string(), "-pix_fmt", "rgba", "-c:v", "pam", "-f", "image2pipe", "-"])
        .stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().map_err(missing)?;
    let mut out = Vec::with_capacity(count);
    let mut from = std::io::BufReader::with_capacity(1 << 20, child.stdout.take().unwrap());
    let read = (|| -> std::io::Result<()> {
        while let Some((w, h)) = pam_header(&mut from)? {
            let mut px = vec![0; w * h * 4];
            from.read_exact(&mut px)?;
            out.push(Picture { w, h, px });
        }
        Ok(())
    })();
    let _ = child.wait();
    if read.is_err() || out.is_empty() {
        return Err("That part of the video could not be read. Check the start time.".into());
    }
    Ok(out)
}

fn pam_header(r: &mut impl std::io::BufRead) -> std::io::Result<Option<(usize, usize)>> {
    let (mut w, mut h) = (0, 0);
    loop {
        let mut line = String::new();
        if r.read_line(&mut line)? == 0 {
            return Ok(None);
        }
        let mut words = line.split_whitespace();
        match (words.next(), words.next().and_then(|v| v.parse().ok())) {
            (Some("WIDTH"), Some(v)) => w = v,
            (Some("HEIGHT"), Some(v)) => h = v,
            (Some("ENDHDR"), _) => return Ok(Some((w, h))),
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn numbered_frames_sort_like_people_expect() {
        let mut v: Vec<PathBuf> = ["dig10.png", "dig2.png", "dig1.png"].iter().map(PathBuf::from).collect();
        v.sort_by_key(|p| natural(p));
        assert_eq!(v, ["dig1.png", "dig2.png", "dig10.png"].map(PathBuf::from));
    }
}
