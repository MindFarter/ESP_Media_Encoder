//! Turns any music into files LCD Wizard's own player reads from an SD card, using FFmpeg.

use crate::film::{self, input, is_link, missing};
use lva_engine::Result;
use serde::{Deserialize, Serialize};
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

pub const SONGS: [&str; 14] = ["wav", "flac", "mp3", "m4a", "aac", "ogg", "opus", "oga", "aif", "aiff", "wma", "wv", "ape", "alac"];
/// LCD Wizard takes interface sounds up to this size.
const SOUND_MOST: u64 = 256 * 1024;
const COVER: u32 = 240;

#[derive(Clone, Copy, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Kind {
    /// FLAC
    Lossless,
    /// MP3
    Small,
    /// A short WAV or MP3 for buttons and alarms
    Sound,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Music {
    pub kind: Kind,
    /// For MP3. 0 lets the music decide: more for busy parts, less for quiet ones.
    pub kbps: u32,
}

impl Default for Music {
    fn default() -> Self {
        Music { kind: Kind::Small, kbps: 256 }
    }
}

impl Music {
    pub fn check(&self) -> Result<()> {
        if [0, 128, 160, 192, 224, 256, 320].contains(&self.kbps) { Ok(()) } else { Err("The MP3 quality must be 128, 160, 192, 224, 256, 320, or 0 for variable.".into()) }
    }
}

#[derive(Clone, Debug, Default)]
pub struct About {
    pub seconds: f32,
    pub bytes: u64,
    codec: String,
    rate: u32,
    channels: u32,
    /// 0 when the original was already compressed with a loss
    bits: u32,
    kbps: u32,
    cover: bool,
    /// The file does not say how long it is, so `seconds` is FFmpeg's guess.
    guessed: bool,
    mp4: bool,
    tags: Vec<(String, String)>,
}

impl About {
    fn tag(&self, name: &str) -> Option<&str> {
        self.tags.iter().find(|t| t.0 == name).map(|t| t.1.trim()).filter(|t| !t.is_empty())
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Done {
    /// "flac", "mp3" or "wav"
    pub kind: String,
    pub seconds: f32,
    pub bytes: u64,
    pub source_bytes: u64,
    /// Every sample was compared with the original and is the same.
    pub exact: bool,
    pub note: String,
}

pub fn probe(source: &str) -> Result<About> {
    let out = Command::new("ffprobe").args(["-v", "warning"]).args(input(source))
        .args(["-show_entries", "stream=codec_type,codec_name,sample_rate,channels,sample_fmt,bits_per_sample,bits_per_raw_sample,bit_rate:stream_tags:stream_disposition=attached_pic:format=format_name,duration,size,bit_rate:format_tags", "-of", "json"])
        .stdin(Stdio::null()).output().map_err(missing)?;
    let bad = || if is_link(source) { "There is no music at that link. It has to go straight to a music file." } else { "That is not music this app can read." }.to_string();
    let v: serde_json::Value = serde_json::from_slice(&out.stdout).map_err(|_| bad())?;
    let streams = v["streams"].as_array().ok_or_else(bad)?;
    let a = streams.iter().find(|s| s["codec_type"] == "audio").ok_or_else(bad)?;
    let n = |v: &serde_json::Value| v.as_str().and_then(|s| s.parse::<f64>().ok()).or(v.as_f64()).unwrap_or(0.0);
    let codec = a["codec_name"].as_str().unwrap_or("").to_string();
    let whole = ["flac", "alac", "wavpack", "ape", "tta", "tak", "truehd"].contains(&codec.as_str()) || codec.starts_with("pcm_");
    let bits = [n(&a["bits_per_raw_sample"]), n(&a["bits_per_sample"])].into_iter().find(|b| *b > 0.0).unwrap_or(match a["sample_fmt"].as_str().unwrap_or("") {
        "s16" | "s16p" => 16.0,
        "u8" | "u8p" => 8.0,
        _ => 24.0,
    }) as u32;
    let mut tags = Vec::new();
    for from in [&v["format"]["tags"], &a["tags"]] {
        for (k, t) in from.as_object().into_iter().flatten() {
            tags.push((k.to_lowercase(), t.as_str().unwrap_or("").to_string()));
        }
    }
    let rate = n(&a["sample_rate"]) as u32;
    if rate == 0 {
        return Err(bad());
    }
    let kbps = [n(&a["bit_rate"]), n(&v["format"]["bit_rate"])].into_iter().find(|b| *b > 0.0).unwrap_or(0.0) / 1000.0;
    Ok(About {
        seconds: n(&v["format"]["duration"]) as f32, bytes: n(&v["format"]["size"]) as u64, codec, rate, channels: n(&a["channels"]) as u32,
        bits: if whole { bits } else { 0 }, kbps: kbps.round() as u32, cover: streams.iter().any(|s| s["disposition"]["attached_pic"] == 1),
        guessed: String::from_utf8_lossy(&out.stderr).contains("Estimating duration"), mp4: film::is_mp4(&v), tags,
    })
}

/// A name every SD card accepts.
pub fn safe(name: &str) -> String {
    let s: String = name.chars().map(|c| if c.is_control() || "<>:\"/\\|?*".contains(c) { ' ' } else { c }).collect();
    let s = s.split_whitespace().collect::<Vec<_>>().join(" ");
    let mut s: String = s.trim_start_matches(['.', ' ']).chars().take(60).collect();
    s.truncate(s.trim_end_matches(['.', ' ']).len());
    if s.is_empty() { "Untitled".into() } else { s }
}

/// Folder and file name, such as "Artist/Album" and "01 Song".
pub fn place(a: &About, file: &str) -> (String, String) {
    let first = |t: &str| a.tag(t).and_then(|v| v.split('/').next()).and_then(|v| v.trim().parse::<u32>().ok());
    let title = safe(a.tag("title").unwrap_or(file));
    let artist = a.tag("album_artist").or(a.tag("artist")).map(safe);
    let album = a.tag("album").map(safe);
    let name = match (first("disc").filter(|d| *d > 1), first("track")) {
        (Some(d), Some(n)) if album.is_some() => format!("{d}-{n:02} {title}"),
        (None, Some(n)) if album.is_some() => format!("{n:02} {title}"),
        _ => title,
    };
    let folder = match (artist, album) {
        (Some(a), Some(b)) => format!("{a}/{b}"),
        (Some(a), None) => a,
        (None, Some(b)) => b,
        (None, None) => String::new(),
    };
    (folder, name)
}

/// Finds the music in a folder and the folders inside it.
pub fn in_folder(folder: &Path) -> Vec<PathBuf> {
    fn look(folder: &Path, deep: u32, out: &mut Vec<PathBuf>) {
        let mut inside: Vec<_> = std::fs::read_dir(folder).into_iter().flatten().flatten().collect();
        inside.sort_by_key(|e| e.file_name());
        for e in inside {
            let (path, Ok(kind)) = (e.path(), e.file_type()) else { continue };
            if e.file_name().to_string_lossy().starts_with('.') {
                continue;
            }
            if kind.is_dir() && deep < 6 {
                look(&path, deep + 1, out);
            } else if kind.is_file() && path.extension().is_some_and(|x| SONGS.contains(&x.to_string_lossy().to_lowercase().as_str())) {
                out.push(path);
            }
        }
    }
    let mut out = Vec::new();
    look(folder, 0, &mut out);
    out
}

/// A picture beside the music, when the file has none of its own.
fn cover_beside(source: &str) -> Option<PathBuf> {
    let here = Path::new(source).parent().filter(|_| !is_link(source))?;
    std::fs::read_dir(here).ok()?.flatten().map(|e| e.path()).find(|p| {
        let name = p.file_name().unwrap_or_default().to_string_lossy().to_lowercase();
        ["cover.jpg", "cover.jpeg", "cover.png", "folder.jpg", "folder.png", "front.jpg", "front.png"].contains(&name.as_str())
    })
}

/// A sum of every sample, as the board would hear them.
fn sum(source: &str) -> Result<Vec<u8>> {
    let out = Command::new("ffmpeg").args(["-v", "error", "-nostdin"]).args(input(source)).args(["-map", "0:a:0", "-c:a", "pcm_s16le", "-f", "md5", "-"])
        .stdin(Stdio::null()).stderr(Stdio::null()).output().map_err(missing)?;
    if out.status.success() { Ok(out.stdout) } else { Err("The music could not be read to its end. The file may be damaged.".into()) }
}

/// Goes through the whole file to learn how long it is.
fn measure(source: &str) -> Result<f32> {
    let out = Command::new("ffmpeg").args(["-v", "error", "-nostdin"]).args(input(source)).args(["-map", "0:a:0", "-c", "copy", "-progress", "pipe:1", "-f", "null", "-"])
        .stdin(Stdio::null()).stderr(Stdio::null()).output().map_err(missing)?;
    String::from_utf8_lossy(&out.stdout).lines().filter_map(|l| l.strip_prefix("out_time_us=")?.parse::<f32>().ok()).last().map(|us| us / 1e6)
        .ok_or("The music could not be read to its end. The file may be damaged.".into())
}

/// Encodes one song. `progress` gets a number from 0 to 1, and returns false to stop.
pub fn encode(source: &str, music: &Music, out: &Path, progress: &dyn Fn(f32) -> bool) -> Result<Done> {
    music.check()?;
    let a = probe(source)?;
    if !is_link(source) || !a.mp4 {
        return make(source, &a, cover_beside(source), music, out, progress);
    }
    let mut copy = out.as_os_str().to_owned();
    copy.push(".source");
    let copy = PathBuf::from(copy);
    let done = film::fetch(source, &copy, true, a.bytes, &|p| progress(p / 2.0)).and_then(|_| make(&copy.to_string_lossy(), &a, None, music, out, &|p| progress(0.5 + p / 2.0)));
    let _ = std::fs::remove_file(&copy);
    done
}

fn make(source: &str, a: &About, beside: Option<PathBuf>, music: &Music, out: &Path, progress: &dyn Fn(f32) -> bool) -> Result<Done> {
    let s = |v: &[&str]| v.iter().map(|v| v.to_string()).collect::<Vec<_>>();
    // Sound chips here are 16-bit stereo. A whole division (96 to 48, 88.2 to 44.1) keeps the most.
    let rate = match a.rate { 0..=48000 => a.rate, r if r % 44100 == 0 => 44100, _ => 48000 };
    let channels = a.channels.clamp(1, 2);
    let mut note = String::new();
    let mut exact = false;
    let (kind, mut args) = match music.kind {
        Kind::Sound => {
            let wav = !a.guessed && 44.0 + a.seconds as f64 * 22050.0 * 2.0 < SOUND_MOST as f64;
            if a.seconds > 32.0 && !a.guessed {
                return Err(format!("That lasts {:.0} seconds. Interface sounds can last up to 32 seconds, because LCD Wizard takes 256 KB at most.", a.seconds));
            }
            if wav { ("wav", s(&["-c:a", "pcm_s16le", "-ar", "22050", "-ac", "1"])) } else { ("mp3", s(&["-c:a", "libmp3lame", "-b:a", "64k", "-ar", "24000", "-ac", "1"])) }
        }
        // Variable comes out near 256, so an MP3 no bigger than that gains nothing.
        _ if a.codec == "mp3" && a.rate <= 48000 && (music.kind == Kind::Lossless || a.kbps <= if music.kbps == 0 { 256 } else { music.kbps }) => {
            note = "Already an MP3, so its sound was left alone.".into();
            ("mp3", s(&["-c:a", "copy"]))
        }
        Kind::Small => ("mp3", s(&["-c:a", "libmp3lame", if music.kbps == 0 { "-q:a" } else { "-b:a" }, &if music.kbps == 0 { "0".into() } else { format!("{}k", music.kbps) }, "-compression_level", "0", "-ar", &rate.max(32000).to_string(), "-ac", &channels.to_string()])),
        Kind::Lossless => {
            exact = a.bits > 0 && a.bits <= 16 && rate == a.rate && channels == a.channels;
            if a.bits == 0 {
                note = "The original was already compressed, so this sounds the same as it, not better.".into();
            } else if !exact {
                note = format!("Made from {}-bit, {} kHz{}. Boards play 16-bit stereo.", a.bits, a.rate as f32 / 1000.0, if a.channels > 2 { " surround" } else { "" });
            }
            // Level 10 is the smallest that stays inside what every FLAC player must handle.
            ("flac", s(&["-c:a", "flac", "-compression_level", "10", "-sample_fmt", "s16", "-ar", &rate.to_string(), "-ac", &channels.to_string()]))
        }
    };
    if !exact && args[1] != "copy" {
        // Finer than 16 bits is rounded with a trace of noise, which sounds better than plain rounding.
        args.extend(s(&["-af", if a.bits > 16 || a.bits == 0 { "aresample=filter_size=64:phase_shift=10:cutoff=0.97:osf=s16:dither_method=triangular" } else { "aresample=filter_size=64:phase_shift=10:cutoff=0.97" }]));
    }
    let song = input(source);
    let mut from = song.clone();
    let mut picture = Vec::new();
    if music.kind != Kind::Sound {
        let beside = beside.filter(|_| !a.cover);
        if let Some(p) = &beside {
            from.extend(input(&p.to_string_lossy()));
        }
        if a.cover || beside.is_some() {
            picture = s(&["-map", if a.cover { "0:v:0" } else { "1:v:0" }, "-c:v", "mjpeg", "-q:v", "4", "-pix_fmt", "yuvj420p",
                "-vf", &format!("scale={COVER}:{COVER}:force_original_aspect_ratio=decrease:force_divisible_by=2"), "-disposition:v:0", "attached_pic", "-metadata:s:v:0", "comment=Cover (front)"]);
        }
        args.extend(s(&["-map_metadata", "0"]));
        // Ogg and Opus keep these with the sound, where the line above does not look.
        for name in ["title", "artist", "album", "album_artist", "track", "disc", "date", "genre"] {
            if let Some(t) = a.tag(name) {
                args.extend(["-metadata".into(), format!("{name}={t}")]);
            }
        }
        if kind == "mp3" {
            args.extend(s(&["-id3v2_version", "3", "-write_id3v1", "1"]));
        }
    } else {
        args.extend(s(&["-map_metadata", "-1", "-fflags", "+bitexact", "-flags:a", "+bitexact"]));
    }
    let run = |from: &[String], picture: &[String]| -> Result<bool> {
        let mut child = crate::film::Running(Command::new("ffmpeg").args(["-v", "error", "-nostdin", "-y"]).args(from).args(["-map", "0:a:0"]).args(picture).args(&args)
            .args(["-progress", "pipe:1", "-f", kind]).arg(out).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().map_err(missing)?);
        for line in BufReader::new(child.0.stdout.take().unwrap()).lines().map_while(|l| l.ok()) {
            if let Some(us) = line.strip_prefix("out_time_us=").and_then(|v| v.parse::<f32>().ok()) {
                if !progress((us / 1e6 / a.seconds.max(0.1)).clamp(0.0, 0.99)) {
                    return Err("Stopped.".into());
                }
            }
        }
        Ok(child.0.wait().map_err(|e| e.to_string())?.success())
    };
    // An odd cover must not cost the song.
    if !run(&from, &picture)? && (picture.is_empty() || !run(&song, &[])?) {
        return Err("The music could not be encoded. The file may be damaged, or the disk full.".into());
    }
    let made = out.to_string_lossy();
    let bytes = std::fs::metadata(out).map_err(|e| e.to_string())?.len();
    let seconds = probe(&made)?.seconds;
    let whole = if a.guessed { measure(source)? } else { a.seconds };
    if whole > 0.0 && (seconds - whole).abs() > 0.5 + whole * 0.01 {
        return Err("The song came out a different length, so it was not kept. The file may be damaged.".into());
    }
    if exact && sum(source)? != sum(&made)? {
        return Err("The copy was not the same as the original, so it was not kept. Please report this.".into());
    }
    if music.kind == Kind::Sound && bytes > SOUND_MOST {
        return Err("That sound is too long for LCD Wizard's 256 KB limit. Trim it first.".into());
    }
    Ok(Done { kind: kind.into(), seconds, bytes, source_bytes: a.bytes, exact, note })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn about(tags: &[(&str, &str)]) -> About {
        About { tags: tags.iter().map(|t| (t.0.into(), t.1.into())).collect(), ..Default::default() }
    }

    #[test]
    fn songs_get_folders_an_sd_card_accepts() {
        assert_eq!(place(&about(&[("artist", "AC/DC"), ("album", "What? Live."), ("title", "One: Two"), ("track", "3/12")]), "x"), ("AC DC/What Live".into(), "03 One Two".into()));
        assert_eq!(place(&about(&[("artist", "A"), ("album", "B"), ("title", "T"), ("track", "4"), ("disc", "2/2")]), "x").1, "2-04 T");
        assert_eq!(place(&about(&[]), "my song"), (String::new(), "my song".into()));
        assert_eq!((safe("../../etc"), safe("..."), safe("a\u{0}b ")), ("etc".into(), "Untitled".into(), "a b".into()));
    }
}
