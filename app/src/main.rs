mod aav;
mod audio;
mod card;
mod film;
mod lan;
mod library;
mod pack;
mod server;
mod source;

use clap::{Parser, Subcommand};
use lva_engine::export::{self, Item};
use lva_engine::motion::Motion;
use lva_engine::pipeline::{self, Background, Repeat, Settings};
use lva_engine::codec::{self, Effort};
use lva_engine::Result;
use std::path::{Path, PathBuf};

/// Turns short 2D animations into tiny .lva files for ESP32 screens running LVGL 9.
#[derive(Parser)]
#[command(version)]
struct Args {
    #[command(subcommand)]
    job: Option<Job>,
}

#[derive(Subcommand)]
enum Job {
    /// Open the encoder in your browser (this is what happens with no command)
    Serve {
        #[arg(long, default_value_t = 8565)]
        port: u16,
        /// Where boards on your home network find the film Library
        #[arg(long, default_value_t = 8566)]
        boards_port: u16,
        /// Do not open the browser
        #[arg(long)]
        no_open: bool,
    },
    /// Make one .lva from a video, GIF, picture or set of frames
    Encode {
        #[arg(required = true)]
        input: Vec<PathBuf>,
        #[arg(short, long)]
        out: PathBuf,
        /// Width x height, such as 50x50
        #[arg(long, default_value = "50x50", value_parser = pair)]
        size: [usize; 2],
        #[arg(long, default_value_t = 12)]
        fps: u32,
        #[arg(long, default_value_t = 16)]
        colours: usize,
        #[arg(long, default_value_t = 0.0)]
        start: f32,
        #[arg(long, default_value_t = 2.0)]
        seconds: f32,
        /// loop, bounce or once
        #[arg(long, default_value = "loop", value_parser = word::<Repeat>)]
        repeat: Repeat,
        /// Keep the background instead of making it see-through
        #[arg(long)]
        keep_background: bool,
        /// Fill the whole size and cut off the overlap
        #[arg(long)]
        fill: bool,
        /// Keep hard pixel edges, for pixel art
        #[arg(long)]
        crisp: bool,
        /// Move one still drawing: spin, swing, bounce, float, pulse, shake or slide
        #[arg(long, default_value = "none", value_parser = word::<Motion>)]
        motion: Motion,
        /// The picture is a spritesheet with this many columns x rows
        #[arg(long, value_parser = pair)]
        sheet: Option<[usize; 2]>,
        /// Easier for the board to play, but usually a larger file
        #[arg(long)]
        fastest: bool,
    },
    /// Encode a film for streaming, as an .lvv file
    Film {
        /// A video file, or a link that goes straight to one
        input: String,
        #[arg(short, long)]
        out: PathBuf,
        /// The panel it has to fit, such as 240x320
        #[arg(long, default_value = "240x320", value_parser = pair)]
        size: [usize; 2],
        #[arg(long, default_value_t = 15)]
        fps: u32,
        /// small, balanced or best
        #[arg(long, default_value = "balanced", value_parser = word::<lva_engine::film::Quality>)]
        quality: lva_engine::film::Quality,
        /// Fill the panel and cut off the edges
        #[arg(long)]
        fill: bool,
        /// Lay a wide film along a tall screen: none, left or right
        #[arg(long, default_value = "none", value_parser = word::<film::Turn>)]
        turn: film::Turn,
        /// Leave out the sound
        #[arg(long)]
        silent: bool,
    },
    /// Encode music for LCD Wizard's player: .flac keeps everything, .mp3 is smaller, .wav is a short interface sound
    Audio {
        /// A music file, or a link that goes straight to one
        input: String,
        #[arg(short, long)]
        out: PathBuf,
        /// MP3 quality: 128, 160, 192, 224, 256 or 320, or 0 for variable
        #[arg(long, default_value_t = 256)]
        kbps: u32,
    },
    /// Show what is in an .lva file, and check it is not damaged
    Inspect { file: PathBuf },
    /// Write my_animations.cpp for LCD Wizard. Give each one as Widget=file.lva
    Export {
        #[arg(required = true)]
        animations: Vec<String>,
        #[arg(short, long, default_value = "my_animations.cpp")]
        out: PathBuf,
        /// Your LCD Wizard code prefix
        #[arg(long, default_value = "ui")]
        prefix: String,
        /// You have your own user_loop() and will call lva_animations() from it
        #[arg(long)]
        own_loop: bool,
    },
}

fn pair(s: &str) -> std::result::Result<[usize; 2], String> {
    s.split_once('x').and_then(|(a, b)| Some([a.parse().ok()?, b.parse().ok()?])).ok_or("write it like 50x50".into())
}

fn word<T: serde::de::DeserializeOwned>(s: &str) -> std::result::Result<T, String> {
    serde_json::from_value(s.into()).map_err(|_| "not one of the choices".into())
}

/// The file it is made from must never be replaced by what is made.
fn not_itself(input: &Path, out: &Path) -> Result<()> {
    match (input.canonicalize(), out.canonicalize()) {
        (Ok(a), Ok(b)) if a == b => Err(format!("{} is the original. Choose another name with -o.", out.display())),
        _ => Ok(()),
    }
}

/// Makes a file under another name first, so a run that fails leaves older files as they were. `name` says what to call it in the end.
fn beside<T>(input: &str, out: &Path, make: impl FnOnce(&Path) -> Result<T>, name: impl FnOnce(&T) -> PathBuf) -> Result<(T, PathBuf)> {
    not_itself(Path::new(input), out)?;
    let part = out.with_file_name(format!(".{}.{}.part", out.file_name().unwrap_or_default().to_string_lossy(), std::process::id()));
    let made = make(&part).and_then(|t| {
        let to = name(&t);
        if to != out && to.exists() {
            return Err(format!("{} is already there. Choose another name with -o.", to.display()));
        }
        std::fs::rename(&part, &to).map_err(|e| format!("could not save {}: {e}", to.display()))?;
        Ok((t, to))
    });
    if made.is_err() {
        let _ = std::fs::remove_file(&part);
    }
    made
}

fn write(p: &PathBuf, d: &[u8]) -> Result<()> {
    std::fs::write(p, d).map_err(|e| format!("could not save {}: {e}", p.display()))
}

fn read(p: &PathBuf) -> Result<Vec<u8>> {
    std::fs::read(p).map_err(|e| format!("could not open {}: {e}", p.display()))
}

fn work(job: Job) -> Result<()> {
    match job {
        Job::Serve { port, boards_port, no_open } => server::run(port, boards_port, !no_open),
        Job::Encode { input, out, size, fps, colours, start, seconds, repeat, keep_background, fill, crisp, motion, sheet, fastest } => {
            input.iter().try_for_each(|i| not_itself(i, &out))?;
            let s = Settings {
                w: size[0], h: size[1], fps, colours, start, seconds, repeat, fill, crisp, motion, sheet,
                background: if keep_background { Background::Keep } else { Background::Auto },
                effort: if fastest { Effort::Fastest } else { Effort::Smallest },
                ..Default::default()
            };
            // Judge the size on its own here: pick the board in the app for board warnings.
            let mut board = pipeline::boards()[0].clone();
            (board.w, board.h) = (s.w, s.h);
            let (file, r) = pipeline::build(source::Source::open(&input)?.frames(&s)?, &s, &board)?;
            write(&out, &file)?;
            println!("{}: {} bytes, {} frames, {} colours, needs {} KB of memory to play, about {} ms for the busiest frame", out.display(), r.bytes, r.frames, r.colours, r.ram.div_ceil(1024), r.busiest_ms);
            r.warnings.iter().for_each(|w| println!("Warning: {}", w.text));
            Ok(())
        }
        Job::Film { input, out, size, fps, quality, fill, turn, silent } => {
            let look = film::Look { w: size[0], h: size[1], fps, quality, fill, turn, sound: !silent };
            let begun = std::time::Instant::now();
            let show = |p: f32| { eprint!("\r{:3.0}%", p * 100.0); true };
            let (s, out) = beside(&input, &out, |part| {
                if !film::is_link(&input) {
                    return film::encode(&input, &look, part, &show);
                }
                let copy = part.with_extension("source");
                let s = film::probe(&input).and_then(|a| film::download(&input, &copy, &a, &show)).and_then(|_| film::encode(&copy.to_string_lossy(), &look, part, &show));
                let _ = std::fs::remove_file(&copy);
                s
            }, |_| out.clone())?;
            println!("\r{}: {} x {}, {:.0} seconds, {:.1} MB, {:.0} KB a second. A normal frame changes {:.0}% of the picture.\nOn an ESP32-S3: about {:.0} ms a frame, or {:.0} ms in busy scenes. Encoded in {:.0} seconds.",
                out.display(), s.w, s.h, s.seconds, s.bytes as f32 / 1048576.0, s.bytes as f32 / 1024.0 / s.seconds.max(0.1), s.changed * 100.0, s.usual_ms, s.busy_ms, begun.elapsed().as_secs_f32());
            if let Some(w) = film::too_busy(&s, fps) {
                println!("Warning: {w}");
            }
            Ok(())
        }
        Job::Audio { input, out, kbps } => {
            let kind = match out.extension().and_then(|e| e.to_str()) {
                Some("flac") => audio::Kind::Lossless,
                Some("mp3") => audio::Kind::Small,
                Some("wav") => audio::Kind::Sound,
                _ => return Err("End the name with .flac, .mp3 or .wav".into()),
            };
            let (d, out) = beside(&input, &out, |part| audio::encode(&input, &audio::Music { kind, kbps }, part, &|p| { eprint!("\r{:3.0}%", p * 100.0); true }), |d| out.with_extension(&d.kind))?;
            println!("\r{}: {:.0} seconds, {:.1} KB, from {:.1} KB. {}{}", out.display(), d.seconds, d.bytes as f32 / 1024.0, d.source_bytes as f32 / 1024.0, if d.exact { "Every sample is the same as the original." } else { "" }, d.note);
            Ok(())
        }
        Job::Inspect { file } => {
            let d = read(&file)?;
            let c = codec::decode(&d)?;
            println!("{} x {}, {} frames, {} ms each, {} colours, {}\n{} bytes, {} compression, needs {} KB of memory to play\nThe file is good.",
                c.w, c.h, c.frames.len(), c.frame_ms, c.palette.len(), if c.looped { "loops" } else { "plays once" }, d.len(), if codec::method(&d) == 2 { "smart" } else { "fast" }, codec::ram_needed(&d).div_ceil(1024));
            Ok(())
        }
        Job::Export { animations, out, prefix, own_loop } => {
            let mut all = Vec::new();
            for a in &animations {
                let (widget, file) = a.split_once('=').ok_or("Give each animation as Widget=file.lva")?;
                all.push((widget, read(&file.into())?));
            }
            let items: Vec<Item> = all.iter().map(|(w, d)| Item { name: w, widgets: w, lva: d }).collect();
            write(&out, export::c_file(&items, None, &prefix, !own_loop)?.as_bytes())?;
            println!("Saved {}. Put it beside the .ino of your LCD Wizard project.", out.display());
            Ok(())
        }
    }
}

fn main() {
    let job = Args::parse().job.unwrap_or(Job::Serve { port: 8565, boards_port: 8566, no_open: false });
    if let Err(e) = work(job) {
        eprintln!("{e}");
        std::process::exit(1);
    }
}
