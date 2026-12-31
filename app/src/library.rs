//! The Library: films, songs and cameras, what is waiting to be encoded or copied to a card, and what each board is doing.

use crate::audio::{self, Done, Music};
use crate::card;
use crate::film::{self, About, Look, Stats};
use lva_engine::Result;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant, SystemTime};

/// Boards keep their place in a file as a signed 32-bit number, less some room to spare.
const CARD_FILM_MOST: u64 = 0x7000_0000;
const VIDEOS: [&str; 13] = ["vav", "mp4", "mkv", "mov", "webm", "avi", "m4v", "mpg", "mpeg", "ts", "wmv", "flv", "ogv"];

#[derive(Clone, Serialize, Deserialize)]
pub struct Film {
    pub id: String,
    pub name: String,
    pub look: Look,
    pub stats: Stats,
    /// Where to carry on from.
    #[serde(default)]
    pub resume_ms: u32,
}

#[derive(Clone, Serialize, Deserialize)]
pub struct Camera {
    pub id: String,
    pub name: String,
    /// Often holds a password, so the page never gets it back.
    link: String,
    pub look: Look,
}

#[derive(Clone, Serialize, Deserialize)]
pub struct Song {
    pub id: String,
    /// Where it goes on a card: "Artist/Album", then "01 Song.flac"
    pub folder: String,
    pub file: String,
    pub music: Music,
    pub done: Done,
}

/// What is kept between runs.
#[derive(Default, Serialize, Deserialize)]
#[serde(default)]
struct Saved {
    /// Boards show this to be let in. It is written into the exported file.
    code: String,
    films: Vec<Film>,
    cameras: Vec<Camera>,
    songs: Vec<Song>,
    folder: Option<PathBuf>,
    folder_look: Look,
    /// Files from the folder that have been dealt with, so deleting a film does not bring it back.
    seen: Vec<String>,
}

enum What {
    Film(Look),
    Song(Music),
    /// Films and songs to copy to a card
    Copy(Vec<String>, PathBuf),
}

enum Made {
    Film(Film),
    Song(Song),
    Copied(String),
}

struct Job {
    id: String,
    name: String,
    source: String,
    /// Delete the source afterwards: it is our own copy.
    ours: bool,
    /// For a file from the watched folder: what to remember once it has been dealt with.
    key: Option<String>,
    what: What,
    stop: Arc<AtomicBool>,
}

/// One line on the page about something that is not ready.
#[derive(Clone, Serialize)]
struct Waiting {
    id: String,
    name: String,
    /// "film", "song" or "copy"
    what: &'static str,
    /// "waiting", "downloading", "encoding", "copying", "finished" or "failed"
    state: &'static str,
    done: f32,
    problem: String,
}

struct Board {
    seen: Instant,
    film: String,
    state: String,
    ms: u32,
    ahead_ms: u32,
    late: u32,
    volume: u32,
    orders: VecDeque<String>,
}

#[derive(Default)]
struct Inside {
    saved: Saved,
    jobs: VecDeque<Job>,
    waiting: Vec<Waiting>,
    running: Option<(String, Arc<AtomicBool>)>,
    /// Files from the folder that were queued since the app was opened
    queued: Vec<String>,
    boards: BTreeMap<String, Board>,
    /// The size of the last panel that asked for films
    panel: Option<(usize, usize)>,
    folder_problem: String,
}

pub struct Library {
    dir: PathBuf,
    inside: Mutex<Inside>,
    work: Condvar,
}

fn random(bytes: usize) -> String {
    // The standard library seeds its hashers from the system's random numbers.
    use std::hash::{BuildHasher, Hasher};
    let mut out = String::new();
    while out.len() < bytes * 2 {
        out += &format!("{:016x}", std::collections::hash_map::RandomState::new().build_hasher().finish());
    }
    out.truncate(bytes * 2);
    out
}

fn name_of(source: &str) -> String {
    let plain = source.split(['?', '#']).next().unwrap_or(source);
    let last = plain.rsplit(['/', '\\']).next().unwrap_or(plain);
    let stem = last.rsplit_once('.').map_or(last, |s| s.0);
    let name = stem.replace("%20", " ").replace(['_', '.'], " ").trim().to_string();
    if name.is_empty() { "Film".into() } else { name }
}

impl Library {
    pub fn open(dir: PathBuf) -> Result<Arc<Library>> {
        std::fs::create_dir_all(&dir).map_err(|e| format!("could not use {}: {e}", dir.display()))?;
        let list = dir.join("library.json");
        let mut saved = Saved::default();
        if let Ok(d) = std::fs::read(&list) {
            match serde_json::from_slice(&d) {
                Ok(s) => saved = s,
                Err(e) => {
                    let _ = std::fs::rename(&list, dir.join("library.damaged.json"));
                    eprintln!("The film list could not be read, so it was put aside: {e}");
                }
            }
        }
        if saved.code.len() != 16 {
            saved.code = random(8);
        }
        // Half finished files from a run that was stopped.
        for f in std::fs::read_dir(&dir).into_iter().flatten().flatten() {
            if f.path().extension().is_some_and(|e| e == "part" || e == "source") {
                let _ = std::fs::remove_file(f.path());
            }
        }
        let lib = Arc::new(Library { dir, inside: Mutex::new(Inside { saved, ..Default::default() }), work: Condvar::new() });
        lib.save(&lib.lock())?;
        let (a, b) = (lib.clone(), lib.clone());
        std::thread::spawn(move || a.encode_all());
        std::thread::spawn(move || loop {
            b.look_in_folder();
            std::thread::sleep(Duration::from_secs(10));
        });
        Ok(lib)
    }

    fn lock(&self) -> MutexGuard<'_, Inside> {
        self.inside.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn save(&self, i: &Inside) -> Result<()> {
        let (part, list) = (self.dir.join("library.json.new"), self.dir.join("library.json"));
        let data = serde_json::to_vec_pretty(&i.saved).map_err(|e| e.to_string())?;
        std::fs::write(&part, data).and_then(|_| private(&part)).and_then(|_| std::fs::rename(&part, &list))
            .map_err(|e| format!("The Library could not be saved: {e}"))
    }

    pub fn code(&self) -> String {
        self.lock().saved.code.clone()
    }

    /// Boards need the home network only once there is something to play.
    pub fn has_anything(&self) -> bool {
        let i = self.lock();
        !i.saved.films.is_empty() || !i.saved.cameras.is_empty()
    }

    fn file(&self, id: &str, kind: &str) -> PathBuf {
        self.dir.join(format!("{id}.{kind}"))
    }

    /// A place to put an upload while it arrives.
    pub fn upload(&self) -> PathBuf {
        self.file(&random(6), "source")
    }

    pub fn add(&self, name: Option<&str>, source: &str, ours: bool, look: Look) -> Result<()> {
        look.check()?;
        let source = source.trim();
        if !film::is_link(source) && !Path::new(source).is_file() {
            return Err("There is no file there. Give the full path, such as /home/me/Videos/film.mp4, or a link that starts with https://".into());
        }
        film::probe(source)?;
        let name = name.map(str::trim).filter(|n| !n.is_empty()).map_or_else(|| name_of(source), name_of);
        self.queue(name, source.into(), ours, None, What::Film(look));
        Ok(())
    }

    /// Adds a song, or every song in a folder.
    pub fn add_music(&self, name: Option<&str>, source: &str, ours: bool, music: Music) -> Result<()> {
        music.check()?;
        let source = source.trim();
        if !film::is_link(source) && Path::new(source).is_dir() {
            let songs = audio::in_folder(Path::new(source));
            if songs.is_empty() {
                return Err("There is no music in that folder.".into());
            }
            for s in songs {
                let s = s.to_string_lossy().into_owned();
                self.queue(name_of(&s), s, false, None, What::Song(music.clone()));
            }
            return Ok(());
        }
        if !film::is_link(source) && !Path::new(source).is_file() {
            return Err("There is nothing there. Give the full path of a song or a folder, such as /home/me/Music, or a link that starts with https://".into());
        }
        audio::probe(source)?;
        let name = name_of(name.map(str::trim).filter(|n| !n.is_empty()).unwrap_or(source));
        self.queue(name, source.into(), ours, None, What::Song(music));
        Ok(())
    }

    /// Copies films and songs to a card, in the folders the board looks in.
    pub fn copy(&self, ids: Vec<String>, to: &str) -> Result<()> {
        let to = PathBuf::from(to.trim());
        if to.as_os_str().is_empty() || !to.is_absolute() || !to.is_dir() {
            return Err("That card is not there. Put it in, or give the full path of its folder.".into());
        }
        let n = ids.len();
        if n == 0 {
            return Err("There is nothing to copy yet.".into());
        }
        self.queue(if n == 1 { "Copy to the card".into() } else { format!("Copy {n} files to the card") }, String::new(), false, None, What::Copy(ids, to));
        Ok(())
    }

    /// The finished file itself, with a name that suits a card. Films say here if they are too big for a board to read from one.
    pub fn finished(&self, id: &str) -> Result<(PathBuf, String, String)> {
        let i = self.lock();
        if let Some(f) = i.saved.films.iter().find(|f| f.id == id) {
            if f.stats.bytes > CARD_FILM_MOST {
                return Err(format!("{} is over 1.8 GB, the most a board can read from a card. Encode it again with Smaller quality, or in two parts.", f.name));
            }
            let plain: String = f.name.chars().map(|c| if c.is_ascii() { c } else { '_' }).collect();
            return Ok((self.file(id, "lvv"), "films".into(), format!("{}.lvv", audio::safe(&plain))));
        }
        let s = i.saved.songs.iter().find(|s| s.id == id).ok_or("That is no longer in the Library.")?;
        Ok((self.file(id, &s.done.kind), if s.folder.is_empty() { "music".into() } else { format!("music/{}", s.folder) }, s.file.clone()))
    }

    fn queue(&self, name: String, source: String, ours: bool, key: Option<String>, what: What) {
        let id = random(6);
        let mut i = self.lock();
        i.waiting.push(Waiting { id: id.clone(), name: name.clone(), what: match what { What::Film(_) => "film", What::Song(_) => "song", What::Copy(..) => "copy" }, state: "waiting", done: 0.0, problem: String::new() });
        i.queued.extend(key.clone());
        i.jobs.push_back(Job { id, name, source, ours, key, what, stop: Default::default() });
        self.work.notify_one();
    }

    fn encode_all(&self) {
        loop {
            let job = {
                let mut i = self.lock();
                loop {
                    if let Some(j) = i.jobs.pop_front() {
                        i.running = Some((j.id.clone(), j.stop.clone()));
                        break j;
                    }
                    i = self.work.wait(i).unwrap_or_else(|e| e.into_inner());
                }
            };
            // One odd film must not stop the rest.
            let done = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.encode(&job)))
                .unwrap_or_else(|_| Err("Something went wrong with that file. Please report it.".into()));
            if job.ours {
                let _ = std::fs::remove_file(&job.source);
            }
            let _ = std::fs::remove_file(self.file(&job.id, "part"));
            let mut i = self.lock();
            i.running = None;
            i.saved.seen.extend(job.key);
            match done {
                Ok(Made::Copied(text)) => {
                    if let Some(w) = i.waiting.iter_mut().find(|w| w.id == job.id) {
                        (w.state, w.problem) = ("finished", text);
                    }
                }
                Ok(made) => {
                    i.waiting.retain(|w| w.id != job.id);
                    match made {
                        Made::Film(f) => i.saved.films.push(f),
                        Made::Song(s) => i.saved.songs.push(s),
                        Made::Copied(_) => {}
                    }
                }
                Err(_) if job.stop.load(Ordering::Relaxed) => i.waiting.retain(|w| w.id != job.id),
                Err(e) => {
                    if let Some(w) = i.waiting.iter_mut().find(|w| w.id == job.id) {
                        (w.state, w.problem) = ("failed", e);
                    }
                }
            }
            if let Err(e) = self.save(&i) {
                eprintln!("{e}");
            }
        }
    }

    fn encode(&self, job: &Job) -> Result<Made> {
        let step = |state: &'static str| move |done: f32| {
            if let Some(w) = self.lock().waiting.iter_mut().find(|w| w.id == job.id) {
                (w.state, w.done) = (state, done);
            }
            !job.stop.load(Ordering::Relaxed)
        };
        let part = self.file(&job.id, "part");
        let look = match &job.what {
            What::Film(look) => look,
            What::Song(music) => {
                let (folder, name) = audio::place(&audio::probe(&job.source)?, &job.name);
                let done = audio::encode(&job.source, music, &part, &step("encoding"))?;
                let (folder, name) = if music.kind == audio::Kind::Sound { ("Interface sounds".into(), audio::safe(&job.name)) } else { (folder, name) };
                std::fs::rename(&part, self.file(&job.id, &done.kind)).map_err(|e| format!("could not save the song: {e}"))?;
                return Ok(Made::Song(Song { id: job.id.clone(), folder, file: format!("{name}.{}", done.kind), music: music.clone(), done }));
            }
            What::Copy(ids, to) => {
                let files = ids.iter().map(|id| self.finished(id)).collect::<Result<Vec<_>>>()?;
                return card::copy(&files, to, &step("copying")).map(Made::Copied);
            }
        };
        let mut source = job.source.clone();
        let copy = self.file(&job.id, "source");
        if film::is_link(&source) {
            let got = film::download(&source, &copy, &film::probe(&source)?, &step("downloading"));
            if got.is_err() {
                let _ = std::fs::remove_file(&copy);
                got?;
            }
            source = copy.to_string_lossy().into_owned();
        }
        let stats = film::encode(&source, look, &part, &step("encoding"));
        if let Ok(s) = &stats {
            film::still(&source, s.seconds, &self.file(&job.id, "jpg"));
        }
        let _ = std::fs::remove_file(&copy);
        let stats = stats?;
        std::fs::rename(&part, self.file(&job.id, "lvv")).map_err(|e| format!("could not save the film: {e}"))?;
        Ok(Made::Film(Film { id: job.id.clone(), name: job.name.clone(), look: look.clone(), stats, resume_ms: 0 }))
    }

    pub fn remove(&self, id: &str) -> Result<()> {
        let mut i = self.lock();
        if let Some((now, stop)) = &i.running {
            if now == id {
                stop.store(true, Ordering::Relaxed);
                return Ok(());
            }
        }
        if let Some(at) = i.jobs.iter().position(|j| j.id == id) {
            let j = i.jobs.remove(at).unwrap();
            if j.ours {
                let _ = std::fs::remove_file(&j.source);
            }
            i.saved.seen.extend(j.key);
        }
        i.waiting.retain(|w| w.id != id);
        if i.saved.films.iter().any(|f| f.id == id) {
            // Only our own files: the film it was made from is left alone.
            let _ = std::fs::remove_file(self.file(id, "lvv"));
            let _ = std::fs::remove_file(self.file(id, "jpg"));
            i.saved.films.retain(|f| f.id != id);
        }
        if let Some(at) = i.saved.songs.iter().position(|s| s.id == id) {
            let _ = std::fs::remove_file(self.file(id, &i.saved.songs[at].done.kind));
            i.saved.songs.remove(at);
        }
        i.saved.cameras.retain(|c| c.id != id);
        self.save(&i)
    }

    pub fn rename(&self, id: &str, name: &str) -> Result<()> {
        let name = name.trim();
        if name.is_empty() {
            return Err("Give it a name.".into());
        }
        let mut i = self.lock();
        i.saved.films.iter_mut().filter(|f| f.id == id).for_each(|f| f.name = name.into());
        i.saved.cameras.iter_mut().filter(|c| c.id == id).for_each(|c| c.name = name.into());
        self.save(&i)
    }

    pub fn add_camera(&self, name: &str, link: &str, look: Look) -> Result<()> {
        look.check()?;
        let link = link.trim();
        if !film::is_camera(link) {
            return Err("A camera address starts with rtsp:// or http://".into());
        }
        film::probe(link)?;
        let mut i = self.lock();
        let name = if name.trim().is_empty() { "Camera".into() } else { name.trim().to_string() };
        i.saved.cameras.push(Camera { id: format!("c{}", random(6)), name, link: link.into(), look: Look { sound: false, ..look } });
        self.save(&i)
    }

    pub fn camera(&self, id: &str) -> Option<(String, Look)> {
        self.lock().saved.cameras.iter().find(|c| c.id == id).map(|c| (c.link.clone(), c.look.clone()))
    }

    /// The finished film, from the last full picture before `ms`. Without a time, it carries on where it was left.
    pub fn play(&self, id: &str, ms: Option<u32>) -> Result<Box<dyn std::io::Read + Send>> {
        let at = self.lock().saved.films.iter().find(|f| f.id == id).map(|f| ms.unwrap_or(f.resume_ms)).ok_or("That film is no longer in the Library.")?;
        Ok(Box::new(film::open(&self.file(id, "lvv"), at)?))
    }

    pub fn still(&self, id: &str) -> Result<Vec<u8>> {
        if !self.lock().saved.films.iter().any(|f| f.id == id) {
            return Err("That film is no longer in the Library.".into());
        }
        std::fs::read(self.file(id, "jpg")).map_err(|_| "There is no picture for that film.".into())
    }

    pub fn watch_folder(&self, folder: &str, look: Look) -> Result<()> {
        look.check()?;
        let mut i = self.lock();
        let folder = folder.trim();
        if folder.is_empty() {
            i.saved.folder = None;
        } else if Path::new(folder).is_dir() {
            i.saved.folder = Some(folder.into());
        } else {
            return Err("There is no folder there. Give the full path, such as /home/me/Videos".into());
        }
        i.folder_problem.clear();
        i.saved.folder_look = look;
        self.save(&i)
    }

    /// Picks up new videos once they have stopped growing.
    fn look_in_folder(&self) {
        let (folder, look, seen, queued) = {
            let i = self.lock();
            let Some(f) = i.saved.folder.clone() else { return };
            (f, i.saved.folder_look.clone(), i.saved.seen.clone(), i.queued.clone())
        };
        let files = match std::fs::read_dir(&folder) {
            Ok(f) => f,
            Err(e) => {
                self.lock().folder_problem = format!("The folder cannot be read at the moment: {e}");
                return;
            }
        };
        self.lock().folder_problem.clear();
        for f in files.flatten() {
            let path = f.path();
            let video = path.extension().is_some_and(|e| VIDEOS.contains(&e.to_string_lossy().to_lowercase().as_str()));
            let Ok(meta) = f.metadata() else { continue };
            let resting = meta.modified().ok().and_then(|m| SystemTime::now().duration_since(m).ok()).is_some_and(|d| d > Duration::from_secs(15));
            let source = path.to_string_lossy().into_owned();
            let key = format!("{source}|{}", meta.len());
            if !video || !meta.is_file() || !resting || seen.contains(&key) || queued.contains(&key) {
                continue;
            }
            self.queue(name_of(&source), source, false, Some(key), What::Film(look.clone()));
        }
    }

    /// The list a board shows: one film a line, in plain letters its font has.
    pub fn for_board(&self, w: usize, h: usize) -> String {
        let plain = |s: &str| s.chars().map(|c| if c.is_ascii_graphic() || c == ' ' { c } else { '_' }).take(60).collect::<String>();
        let mut i = self.lock();
        if (32..=lva_engine::film::MAX_SIDE).contains(&w) && (32..=lva_engine::film::MAX_SIDE).contains(&h) {
            i.panel = Some((w, h));
        }
        let films = i.saved.films.iter().rev().filter(|f| f.stats.w <= w && f.stats.h <= h).map(|f| (&f.id, &f.name, (f.stats.seconds * 1000.0) as u32, f.resume_ms));
        let cameras = i.saved.cameras.iter().filter(|c| c.look.w <= w && c.look.h <= h).map(|c| (&c.id, &c.name, 0, 0));
        films.chain(cameras).take(50).map(|(id, name, len, at)| format!("{id}\t{len}\t{at}\t{}\n", plain(name))).collect()
    }

    /// A board says what it is doing, and gets its next order back.
    pub fn report(&self, board: &str, q: &HashMap<String, String>) -> String {
        let n = |k: &str| q.get(k).and_then(|v| v.parse().ok()).unwrap_or(0);
        let word = |k: &str| q.get(k).map(|s| s.chars().filter(|c| c.is_ascii_alphanumeric()).take(20).collect::<String>()).unwrap_or_default();
        let mut i = self.lock();
        i.boards.retain(|_, b| b.seen.elapsed() < Duration::from_secs(3600));
        if i.boards.len() >= 50 && !i.boards.contains_key(board) {
            return String::new();
        }
        let b = i.boards.entry(board.into()).or_insert_with(|| Board {
            seen: Instant::now(), film: String::new(), state: String::new(), ms: 0, ahead_ms: 0, late: 0, volume: 0, orders: VecDeque::new(),
        });
        (b.seen, b.film, b.state, b.ms) = (Instant::now(), word("film"), word("state"), n("ms"));
        (b.ahead_ms, b.late, b.volume) = (n("ahead"), n("late"), n("volume"));
        let order = b.orders.pop_front().unwrap_or_default();
        let (film, state, ms) = (b.film.clone(), b.state.clone(), b.ms);
        if let Some(f) = i.saved.films.iter_mut().find(|f| f.id == film) {
            let end = (f.stats.seconds * 1000.0) as u32;
            let at = if state == "ended" || ms + 15_000 > end || ms < 10_000 { 0 } else if state == "playing" || state == "paused" { ms } else { f.resume_ms };
            // Not every second: only when it is worth a write.
            if at.abs_diff(f.resume_ms) > 10_000 || (state != "playing" && at != f.resume_ms) {
                f.resume_ms = at;
                let _ = self.save(&i);
            }
        }
        order
    }

    pub fn order(&self, board: &str, order: &str) -> Result<()> {
        let mut words = order.split(' ');
        let good = match (words.next(), words.next(), words.next(), words.next()) {
            (Some("play"), Some(id), Some(ms), None) => id.chars().all(|c| c.is_ascii_alphanumeric()) && ms.parse::<u32>().is_ok(),
            (Some("seek" | "volume"), Some(n), None, None) => n.parse::<u32>().is_ok(),
            (Some("pause" | "resume" | "stop"), None, None, None) => true,
            _ => false,
        };
        if !good {
            return Err("That is not something a board can do.".into());
        }
        let mut i = self.lock();
        let b = i.boards.get_mut(board).filter(|b| b.seen.elapsed() < Duration::from_secs(10)).ok_or("That board is not answering.")?;
        if b.orders.len() > 8 {
            b.orders.pop_front();
        }
        b.orders.push_back(order.into());
        Ok(())
    }

    pub fn listing(&self) -> Value {
        let i = self.lock();
        let films: Vec<_> = i.saved.films.iter().rev().map(|f| {
            let mut v = json!(f);
            v["warning"] = json!(film::too_busy(&f.stats, f.look.fps));
            v
        }).collect();
        let cameras: Vec<_> = i.saved.cameras.iter().map(|c| json!({ "id": c.id, "name": c.name, "look": c.look })).collect();
        let boards: Vec<_> = i.boards.iter().filter(|(_, b)| b.seen.elapsed() < Duration::from_secs(10)).map(|(id, b)| json!({
            "id": id, "film": b.film, "state": b.state, "ms": b.ms, "ahead_ms": b.ahead_ms, "late": b.late, "volume": b.volume })).collect();
        json!({ "films": films, "songs": i.saved.songs, "cards": card::list(), "waiting": i.waiting, "cameras": cameras, "boards": boards, "panel": i.panel,
            "folder": i.saved.folder, "folder_look": i.saved.folder_look, "folder_problem": i.folder_problem })
    }
}

/// Only you should be able to read a file with camera passwords in it.
fn private(p: &Path) -> std::io::Result<()> {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(p, std::fs::Permissions::from_mode(0o600))?;
    }
    let _ = p;
    Ok(())
}

pub fn look_at(source: &str) -> Result<About> {
    film::probe(source.trim())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_come_from_links_and_files() {
        assert_eq!(name_of("https://example.org/a/Night_of%20Film.mp4?x=1"), "Night of Film");
        assert_eq!(name_of("/home/me/My.Film.2024.mkv"), "My Film 2024");
    }

    #[test]
    fn boards_get_only_real_orders() {
        let dir = std::env::temp_dir().join(format!("lvv-library-{}", std::process::id()));
        let lib = Library::open(dir.clone()).unwrap();
        assert!(lib.order("b1", "pause").is_err(), "an unknown board");
        lib.report("b1", &HashMap::new());
        for bad in ["", "play", "play ../x 0", "volume loud", "stop now", "reboot"] {
            assert!(lib.order("b1", bad).is_err(), "{bad}");
        }
        lib.order("b1", "play abc123 5000").unwrap();
        assert_eq!(lib.report("b1", &HashMap::new()), "play abc123 5000");
        assert_eq!(lib.report("b1", &HashMap::new()), "");
        let code = lib.code();
        assert_eq!((code.len(), Library::open(dir.clone()).unwrap().code()), (16, code));
        std::fs::remove_dir_all(dir).unwrap();
    }
}
