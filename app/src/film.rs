//! Turns whole films and live cameras into `.lvv` streams, using FFmpeg to read them.

use crate::aav;
use lva_engine::film::{self, Encoder, Head, Quality, Sound, Yuv};
use lva_engine::Result;
use serde::{Deserialize, Serialize};
use std::io::{BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::Path;
use std::process::{Child, Command, Stdio};

pub const RATE: u32 = 32000;
/// A full picture this often, so skipping is quick.
const FULL_EVERY_MS: u32 = 5000;
/// Sound is sent this far ahead of the picture it goes with. The player relies on it.
const SOUND_AHEAD_MS: u32 = 400;

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Turn {
    None,
    Left,
    Right,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct Look {
    /// The panel or screen the film has to fit.
    pub w: usize,
    pub h: usize,
    pub fps: u32,
    pub quality: Quality,
    /// Cut off the edges to fill the panel, instead of leaving bars.
    pub fill: bool,
    /// Lay a wide film along a tall screen.
    pub turn: Turn,
    pub sound: bool,
}

impl Default for Look {
    fn default() -> Self {
        Look { w: 240, h: 320, fps: 15, quality: Quality::Balanced, fill: false, turn: Turn::None, sound: true }
    }
}

impl Look {
    pub fn check(&self) -> Result<()> {
        if self.w < 32 || self.h < 32 || self.w > film::MAX_SIDE || self.h > film::MAX_SIDE {
            return Err(format!("The panel must be 32 to {} pixels each way.", film::MAX_SIDE));
        }
        if !(5..=30).contains(&self.fps) {
            return Err("The speed must be between 5 and 30 frames a second.".into());
        }
        Ok(())
    }

    fn frame_ms(&self) -> f32 {
        1000.0 / self.fps as f32
    }

    /// The size to encode, in whole blocks, for a source of this shape.
    fn size(&self, about: &About) -> (usize, usize) {
        let (mut w, mut h) = (about.w as f32, about.h as f32);
        if self.turn != Turn::None {
            std::mem::swap(&mut w, &mut h);
        }
        let blocks = |v: f32, most: usize| (((v / 16.0).round() as usize) * 16).clamp(16, most / 16 * 16);
        if self.fill {
            return (self.w / 16 * 16, self.h / 16 * 16);
        }
        let s = (self.w as f32 / w).min(self.h as f32 / h);
        (blocks(w * s, self.w), blocks(h * s, self.h))
    }

    fn filter(&self, w: usize, h: usize, live: bool) -> String {
        let turn = match self.turn {
            Turn::None => "",
            Turn::Left => "transpose=2,",
            Turn::Right => "transpose=1,",
        };
        let speed = if live { format!("fps={}", self.fps) } else { format!("fps={}:start_time=0", self.fps) };
        // A light clean-up: noise would make every block look changed.
        format!("{speed},{turn}scale={w}:{h}:force_original_aspect_ratio=increase:flags=lanczos:out_color_matrix=bt601:out_range=full,crop={w}:{h},hqdn3d=1:1:2:2,format=yuv420p")
    }
}

#[derive(Clone, Debug, Serialize)]
pub struct About {
    pub seconds: f32,
    pub bytes: u64,
    /// Shape as it should look, after any turning and stretching the file asks for.
    pub w: usize,
    pub h: usize,
    pub sound: bool,
    /// An MP4 or its relatives, whose index can be at the end
    #[serde(skip)]
    pub mp4: bool,
}

pub fn is_link(s: &str) -> bool {
    s.starts_with("http://") || s.starts_with("https://")
}

pub fn is_camera(s: &str) -> bool {
    is_link(s) || s.starts_with("rtsp://") || s.starts_with("rtsps://")
}

/// FFmpeg may only open the kind of source it was given, whatever a playlist inside it says.
pub fn input(source: &str) -> Vec<String> {
    let s = |v: &[&str]| v.iter().map(|v| v.to_string()).collect::<Vec<_>>();
    if source.starts_with("rtsp") {
        s(&["-protocol_whitelist", "rtsp,rtsps,rtp,srtp,udp,tcp,tls,crypto", "-rtsp_transport", "tcp", "-timeout", "10000000", "-i", source])
    } else if is_link(source) {
        s(&["-protocol_whitelist", "http,https,tcp,tls,crypto", "-rw_timeout", "15000000", "-i", source])
    } else {
        s(&["-protocol_whitelist", "file", "-i", &format!("file:{source}")])
    }
}

pub fn missing(e: std::io::Error) -> String {
    if e.kind() == std::io::ErrorKind::NotFound {
        "Films and cameras need FFmpeg, which is not installed. On Ubuntu: sudo apt install ffmpeg.".into()
    } else {
        format!("FFmpeg would not start: {e}")
    }
}

pub fn is_mp4(probed: &serde_json::Value) -> bool {
    probed["format"]["format_name"].as_str().is_some_and(|f| f.contains("mp4"))
}

pub fn probe(source: &str) -> Result<About> {
    if aav::is(source) {
        return Ok(aav::open(source)?.about());
    }
    let out = Command::new("ffprobe").args(["-v", "error"]).args(input(source))
        .args(["-show_entries", "stream=codec_type,width,height,sample_aspect_ratio:stream_side_data=rotation:stream_disposition=attached_pic:format=format_name,duration,size", "-of", "json"])
        .stdin(Stdio::null()).output().map_err(missing)?;
    let bad = || if is_camera(source) && !is_link(source) { "That camera did not answer. Check its address, name and password.".to_string() }
        else if is_link(source) { "There is no video at that link. It has to go straight to a video file, not to a page that shows one.".into() }
        else { "That is not a video this app can read.".into() };
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).map_err(|_| bad())?;
    let streams = v["streams"].as_array().ok_or_else(bad)?;
    let of = |k: &str| streams.iter().find(|s| s["codec_type"] == k && s["disposition"]["attached_pic"] != 1);
    let video = of("video").ok_or_else(bad)?;
    let (mut w, mut h) = (video["width"].as_f64().unwrap_or(0.0), video["height"].as_f64().unwrap_or(0.0));
    if w < 1.0 || h < 1.0 {
        return Err(bad());
    }
    if let Some((a, b)) = video["sample_aspect_ratio"].as_str().and_then(|r| r.split_once(':')).and_then(|(a, b)| Some((a.parse::<f64>().ok()?, b.parse::<f64>().ok()?))) {
        if a > 0.0 && b > 0.0 {
            w *= a / b;
        }
    }
    let turned = video["side_data_list"].as_array().into_iter().flatten().filter_map(|d| d["rotation"].as_f64()).any(|r| (r as i64) % 180 != 0);
    if turned {
        std::mem::swap(&mut w, &mut h);
    }
    let text = |k: &str| v["format"][k].as_str().and_then(|s| s.parse::<f64>().ok()).unwrap_or(0.0);
    Ok(About { seconds: text("duration") as f32, bytes: text("size") as u64, w: w as usize, h: h as usize, sound: of("audio").is_some(), mp4: is_mp4(&v) })
}

/// Stops FFmpeg when it goes out of use, however that happens.
pub struct Running(pub Child);

impl Drop for Running {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn start(before: &[&str], source: &str, after: &[&str]) -> Result<(Running, BufReader<std::process::ChildStdout>)> {
    start_from(before, &input(source), after)
}

fn start_from(before: &[&str], input: &[String], after: &[&str]) -> Result<(Running, BufReader<std::process::ChildStdout>)> {
    let mut child = Command::new("ffmpeg").args(["-v", "error", "-nostdin"]).args(before).args(input).args(after).arg("-")
        .stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().map_err(missing)?;
    let out = child.stdout.take().unwrap();
    Ok((Running(child), BufReader::with_capacity(1 << 20, out)))
}

/// The pictures of a .vav film, by way of FFmpeg. The last part says what went wrong with them, once they have ended.
fn start_aav(source: &str, seconds: f32, after: &[&str]) -> Result<(Running, BufReader<std::process::ChildStdout>, std::thread::JoinHandle<Result<()>>)> {
    let film = aav::open(source)?;
    let mut child = Command::new("ffmpeg").args(["-v", "error", "-f", "yuv4mpegpipe", "-i", "pipe:0"]).args(after).arg("pipe:1")
        .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().map_err(missing)?;
    let (into, out) = (child.stdin.take().unwrap(), child.stdout.take().unwrap());
    let source = source.to_string();
    let feed = std::thread::spawn(move || film.write(&source, seconds, BufWriter::with_capacity(1 << 20, into)));
    Ok((Running(child), BufReader::with_capacity(1 << 20, out), feed))
}

/// Fills `buf` as far as it can, and says how much it got.
fn fill(from: &mut impl Read, buf: &mut [u8]) -> usize {
    let mut n = 0;
    while n < buf.len() {
        match from.read(&mut buf[n..]) {
            Ok(0) => break,
            Ok(k) => n += k,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
            Err(_) => break,
        }
    }
    n
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Stats {
    pub w: usize,
    pub h: usize,
    pub seconds: f32,
    pub bytes: u64,
    /// Share of the picture that is sent again in a normal frame, from 0 to 1.
    pub changed: f32,
    /// Rough time an ESP32-S3 needs for a normal frame, and for a busy one, in milliseconds.
    pub usual_ms: f32,
    pub busy_ms: f32,
    pub sound: bool,
}

/// Encodes a whole film. `progress` gets a number from 0 to 1, and returns false to stop.
pub fn encode(source: &str, look: &Look, out: &Path, progress: &dyn Fn(f32) -> bool) -> Result<Stats> {
    look.check()?;
    let about = probe(source)?;
    let (w, h) = look.size(&about);
    let sound = look.sound && about.sound;
    let disk = |e: std::io::Error| format!("could not save the film: {e}");
    let head = |frames: u32, length_ms: u32, index_at: u64| film::header(&Head {
        w, h, frame_us: 1_000_000 / look.fps, frames, length_ms, rate: if sound { RATE as u16 } else { 0 }, channels: if sound { 2 } else { 0 }, live: false, index_at,
    }, look.quality);

    let mut to = BufWriter::with_capacity(1 << 20, std::fs::File::create(out).map_err(disk)?);
    let first = head(0, 0, 0);
    to.write_all(&first).map_err(disk)?;
    let mut at = first.len() as u64;
    let filter = look.filter(w, h, false);
    let aav = if aav::is(source) { Some(aav::open(source)?) } else { None };
    let (_video, mut video, feed) = if let Some(a) = &aav {
        let (run, out, feed) = start_aav(source, 0.0, &["-vf", &format!("{}{filter}", a.colours()), "-f", "rawvideo"])?;
        (run, out, Some(feed))
    } else {
        let (run, out) = start(&[], source, &["-map", "0:V:0", "-an", "-sn", "-vf", &filter, "-f", "rawvideo"])?;
        (run, out, None)
    };
    let from = aav.as_ref().map_or_else(|| input(source), |a| a.sound(source));
    let mut audio = match sound {
        true => Some(start_from(&[], &from, &["-map", "0:a:0", "-vn", "-sn", "-ac", "2", "-ar", "32000", "-af", "aresample=async=1000:first_pts=0", "-f", "s16le"])?),
        false => None,
    };

    let mut enc = Encoder::new(w, h, look.frame_ms(), look.quality);
    let mut speaker = Sound::default();
    let (mut heard, mut next_full) = (0u64, 0u32);
    let mut index: Vec<(u32, u64)> = Vec::new();
    let mut work: Vec<(f32, u32)> = Vec::new();
    let mut picture = vec![0u8; w * h * 3 / 2];
    let mut pcm = vec![0u8; film::SAMPLES * 4];
    let mut frames = 0u32;
    let mut put = |to: &mut BufWriter<_>, r: Vec<u8>| -> Result<()> {
        at += r.len() as u64;
        to.write_all(&r).map_err(disk)
    };
    let mut written = first.len() as u64;
    while fill(&mut video, &mut picture) == picture.len() {
        let ms = (frames as u64 * 1000 / look.fps as u64) as u32;
        let (data, did) = enc.frame(&Yuv::new(&picture, w, h), ms >= next_full);
        // A starting point goes in front of its sound, so playing from there has both.
        let r = film::record(if did.full { film::FULL } else { film::CHANGES }, ms, &data);
        if did.full {
            index.push((ms, written));
            next_full = ms + FULL_EVERY_MS;
        }
        written += r.len() as u64;
        put(&mut to, r)?;
        if let Some((_, from)) = &mut audio {
            while heard * 1000 / RATE as u64 <= (ms + SOUND_AHEAD_MS) as u64 {
                // Sound that ends early becomes silence, because the picture follows the sound.
                let n = fill(from, &mut pcm);
                pcm[n..].fill(0);
                let s: Vec<i16> = pcm.chunks_exact(2).map(|b| i16::from_le_bytes([b[0], b[1]])).collect();
                let r = film::record(film::SOUND, (heard * 1000 / RATE as u64) as u32, &speaker.encode(&s));
                written += r.len() as u64;
                put(&mut to, r)?;
                heard += film::SAMPLES as u64;
            }
        }
        work.push((did.board_ms(), did.sent as u32));
        frames += 1;
        if frames % 15 == 0 && !progress((ms as f32 / 1000.0 / about.seconds.max(0.1)).min(0.999)) {
            return Err("Stopped.".into());
        }
    }
    if let Some(feed) = feed {
        feed.join().map_err(|_| "That .vav film could not be read.")??;
    }
    if frames == 0 {
        return Err("No pictures could be read from that video.".into());
    }
    let length = (frames as u64 * 1000 / look.fps as u64) as u32;
    put(&mut to, film::record(film::END, length, &[]))?;
    let index_at = written + 8;
    let mut list = b"IDX1".to_vec();
    list.extend((index.len() as u32).to_le_bytes());
    for (ms, place) in &index {
        list.extend(ms.to_le_bytes());
        list.extend(place.to_le_bytes());
    }
    put(&mut to, list)?;
    let mut file = to.into_inner().map_err(|e| disk(e.into_error()))?;
    file.seek(SeekFrom::Start(0)).and_then(|_| file.write_all(&head(frames, length, index_at))).and_then(|_| file.sync_all()).map_err(disk)?;

    let blocks = (w * h / 256) as f32;
    let mean = |f: &dyn Fn(&(f32, u32)) -> f32| work.iter().map(f).sum::<f32>() / work.len() as f32;
    let (usual_ms, changed) = (mean(&|w| w.0), mean(&|w| w.1 as f32) / blocks);
    let mut sorted: Vec<f32> = work.iter().map(|w| w.0).collect();
    sorted.sort_by(f32::total_cmp);
    Ok(Stats { w, h, seconds: length as f32 / 1000.0, bytes: at, changed, usual_ms, busy_ms: sorted[sorted.len() * 19 / 20], sound })
}

/// A finished film, opened at the last full picture before `ms`.
pub fn open(path: &Path, ms: u32) -> Result<impl Read> {
    let bad = || "That film could not be read. Try encoding it again.".to_string();
    let mut f = std::fs::File::open(path).map_err(|_| "That film is no longer in the Library.")?;
    let mut head = vec![0; 40];
    f.read_exact(&mut head).map_err(|_| bad())?;
    let size = u16::from_le_bytes([head[6], head[7]]) as usize;
    let index_at = u64::from_le_bytes(head[28..36].try_into().unwrap());
    if &head[..4] != b"LVV1" || !(40..4096).contains(&size) || index_at == 0 {
        return Err(bad());
    }
    head.resize(size, 0);
    f.read_exact(&mut head[40..]).map_err(|_| bad())?;
    f.seek(SeekFrom::Start(index_at)).map_err(|e| e.to_string())?;
    let mut list = Vec::new();
    (&f).take(16 << 20).read_to_end(&mut list).map_err(|e| e.to_string())?;
    let entries = list.get(8..).unwrap_or(&[]).chunks_exact(12).map(|e| (u32::from_le_bytes(e[..4].try_into().unwrap()), u64::from_le_bytes(e[4..].try_into().unwrap())));
    let from = entries.take_while(|e| e.0 <= ms).last().map_or(size as u64, |e| e.1);
    if from > index_at {
        return Err(bad());
    }
    f.seek(SeekFrom::Start(from)).map_err(|e| e.to_string())?;
    Ok(std::io::Cursor::new(head).chain(BufReader::with_capacity(1 << 16, f).take(index_at - from)))
}

/// Streams a camera until `send` says to stop. Old pictures are dropped, so the delay cannot build up.
pub fn watch(source: &str, look: &Look, mut send: impl FnMut(&[u8]) -> bool) -> Result<()> {
    use std::sync::{Arc, Condvar, Mutex};
    look.check()?;
    let about = probe(source)?;
    let (w, h) = look.size(&about);
    let head = film::header(&Head { w, h, frame_us: 1_000_000 / look.fps, frames: 0, length_ms: 0, rate: 0, channels: 0, live: true, index_at: 0 }, look.quality);
    if !send(&head) {
        return Ok(());
    }
    let filter = look.filter(w, h, true);
    let (running, mut video) = start(&["-fflags", "nobuffer", "-flags", "low_delay"], source, &["-map", "0:V:0", "-an", "-sn", "-vf", &filter, "-f", "rawvideo"])?;
    // The newest picture, and whether the camera has finished.
    let slot = Arc::new((Mutex::new((None::<Vec<u8>>, false)), Condvar::new()));
    let fresh = slot.clone();
    std::thread::spawn(move || loop {
        let mut picture = vec![0u8; w * h * 3 / 2];
        let done = fill(&mut video, &mut picture) < picture.len();
        let mut s = fresh.0.lock().unwrap();
        s.1 = done;
        if !done {
            s.0 = Some(picture);
        }
        fresh.1.notify_one();
        if done {
            return;
        }
    });
    let begun = std::time::Instant::now();
    let mut enc = Encoder::new(w, h, look.frame_ms(), look.quality);
    let mut next_full = 0;
    loop {
        let picture = {
            let guard = slot.0.lock().unwrap();
            let (mut s, late) = slot.1.wait_timeout_while(guard, std::time::Duration::from_secs(20), |s| s.0.is_none() && !s.1).unwrap();
            if late.timed_out() || s.0.is_none() {
                break;
            }
            s.0.take().unwrap()
        };
        let ms = begun.elapsed().as_millis() as u32;
        let (data, did) = enc.frame(&Yuv::new(&picture, w, h), ms >= next_full);
        if did.full {
            next_full = ms + FULL_EVERY_MS * 2;
        }
        if !send(&film::record(if did.full { film::FULL } else { film::CHANGES }, ms, &data)) {
            break;
        }
    }
    drop(running);
    Ok(())
}

/// Saves a link's video without changing it, so a slow site cannot spoil the encoding.
pub fn download(link: &str, to: &Path, about: &About, progress: &dyn Fn(f32) -> bool) -> Result<()> {
    fetch(link, to, about.mp4, about.bytes, progress)
}

/// An MP4 is saved byte for byte: its index can be at the end, and not every site lets FFmpeg go there and back.
pub fn fetch(link: &str, to: &Path, mp4: bool, bytes: u64, progress: &dyn Fn(f32) -> bool) -> Result<()> {
    let stopped = || Err("The download stopped before it finished. Try the link again.".to_string());
    let (before, after): (&[&str], &[&str]) = if mp4 { (&["-f", "data"], &["-map", "0", "-c", "copy", "-f", "data"]) } else { (&[], &["-map", "0:V:0", "-map", "0:a:0?", "-c", "copy", "-f", "matroska"]) };
    let mut child = Running(Command::new("ffmpeg").args(["-v", "error", "-nostdin", "-y", "-reconnect", "1", "-reconnect_streamed", "1"]).args(before).args(input(link))
        .args(after).arg(to)
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).spawn().map_err(missing)?);
    loop {
        if let Some(done) = child.0.try_wait().map_err(|e| e.to_string())? {
            let whole = !mp4 || std::fs::metadata(to).is_ok_and(|m| m.len() >= bytes);
            return if done.success() && whole { Ok(()) } else { stopped() };
        }
        let have = std::fs::metadata(to).map_or(0, |m| m.len());
        if !progress((have as f32 / bytes.max(1) as f32).min(0.999)) {
            return Err("Stopped.".into());
        }
        std::thread::sleep(std::time::Duration::from_millis(300));
    }
}

/// A small still for the Library page. A film without one still works.
pub fn still(source: &str, seconds: f32, to: &Path) {
    if aav::is(source) {
        let colours = aav::open(source).map_or("", |a| a.colours());
        if let Ok((_run, mut out, _)) = start_aav(source, seconds * 0.12, &["-frames:v", "1", "-vf", &format!("{colours}scale=240:-2"), "-f", "mjpeg"]) {
            let mut picture = Vec::new();
            if out.read_to_end(&mut picture).is_ok() && !picture.is_empty() {
                let _ = std::fs::write(to, picture);
            }
        }
        return;
    }
    let at = (seconds * 0.12).to_string();
    let _ = Command::new("ffmpeg").args(["-v", "error", "-nostdin", "-y", "-ss", &at]).args(input(source))
        .args(["-map", "0:V:0", "-frames:v", "1", "-vf", "scale=240:-2", "-f", "mjpeg"]).arg(to)
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).status();
}

pub fn too_busy(s: &Stats, fps: u32) -> Option<String> {
    let each = 1000.0 / fps as f32;
    (s.busy_ms > each * 0.8).then(|| format!("Busy scenes need about {:.0} ms a frame on an ESP32-S3, and each frame lasts {each:.0} ms. If it stutters, use fewer frames a second, a smaller panel or Smaller quality.", s.busy_ms))
}
