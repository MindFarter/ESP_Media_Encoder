//! The screen people use, served to this computer only.

use crate::audio::Music;
use crate::film::{self, Look};
use crate::lan;
use crate::library::{self, Library};
use crate::pack::{About, Pack};
use crate::source::Source;
use lva_engine::pipeline::{self, Board, Settings};
use lva_engine::{codec, export, Result};
use serde::Deserialize;
use serde_json::{json, Value};
use std::collections::HashMap;
use std::io::{Cursor, Read, Write};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use tiny_http::{Header, Method, Request, Response, Server};

const PAGE: &str = include_str!("../web/index.html");
const BIGGEST_UPLOAD: usize = 500 << 20;

struct State {
    files: Vec<PathBuf>,
    source: Option<Source>,
    made: Option<Vec<u8>>,
    pack: Pack,
    temp: PathBuf,
    saved_pack: PathBuf,
}

enum Reply {
    Json(Value),
    Data(&'static str, Vec<u8>),
    Save(String, Vec<u8>),
    Film(Box<dyn Read + Send>),
    /// A finished file: its place, name and kind
    File(PathBuf, String, &'static str),
}

pub fn run(port: u16, boards_port: u16, open: bool) -> Result<()> {
    let server = Server::http(("127.0.0.1", port))
        .map_err(|_| format!("Port {port} is busy. The encoder may already be open, or choose another: --port {}", port + 1))?;
    let temp = std::env::temp_dir().join(format!("esp32-media-encoder-{}", std::process::id()));
    make_dir(&temp)?;
    move_old_data();
    let saved_pack = data_dir().join("current-pack.zip");
    let mut pack = Pack::default();
    if let Ok(d) = std::fs::read(&saved_pack) {
        match Pack::open(&d) {
            Ok(p) => pack = p,
            Err(e) => {
                let _ = std::fs::rename(&saved_pack, saved_pack.with_extension("damaged.zip"));
                eprintln!("The pack from last time could not be opened, so it was put aside: {e}");
            }
        }
    }
    let lib = Library::open(data_dir().join("library"))?;
    lan::start(lib.clone(), boards_port);
    let url = format!("http://localhost:{port}");
    println!("ESP32_Media_Encoder is running. Open {url}\nPress Ctrl+C to stop it.");
    if open {
        open_browser(&url);
    }
    let state = Mutex::new(State { files: vec![], source: None, made: None, pack, temp, saved_pack });
    std::thread::scope(|t| {
        for _ in 0..8 {
            t.spawn(|| for r in server.incoming_requests() { answer(r, &state, &lib, (port, boards_port)) });
        }
    });
    Ok(())
}

fn make_dir(p: &PathBuf) -> Result<()> {
    std::fs::create_dir_all(p).map_err(|e| format!("could not use {}: {e}", p.display()))
}

fn data_dir() -> PathBuf {
    let var = |v: &str| std::env::var_os(v).filter(|v| !v.is_empty()).map(PathBuf::from);
    var("XDG_DATA_HOME").or_else(|| var("APPDATA")).or_else(|| var("HOME").map(|h| h.join(".local/share")))
        .unwrap_or_else(std::env::temp_dir).join("esp32_media_encoder")
}

/// Brings the pack, films and boards' code along from when the app was called ESP_Video_Encoder.
fn move_old_data() {
    let (old, new) = (data_dir().with_file_name("esp_video_encoder"), data_dir());
    if old.is_dir() && !new.exists() {
        if let Err(e) = std::fs::rename(&old, &new) {
            eprintln!("Your films and icons from ESP_Video_Encoder are still in {} and could not be moved: {e}", old.display());
        }
    }
}

fn open_browser(url: &str) {
    let (cmd, args): (&str, &[&str]) = if cfg!(windows) { ("cmd", &["/C", "start"]) } else if cfg!(target_os = "macos") { ("open", &[]) } else { ("xdg-open", &[]) };
    let quiet = std::process::Stdio::null;
    let _ = std::process::Command::new(cmd).args(args).arg(url).stdout(quiet()).stderr(quiet()).spawn();
}

/// Other websites open in the same browser must not be able to use this server.
fn from_this_page(r: &Request, port: u16) -> bool {
    let head = |n: &'static str| r.headers().iter().find(|h| h.field.equiv(n)).map(|h| h.value.as_str().to_string());
    let hosts = [format!("localhost:{port}"), format!("127.0.0.1:{port}")];
    head("Host").is_some_and(|h| hosts.contains(&h))
        && head("Origin").is_none_or(|o| hosts.iter().any(|h| o == format!("http://{h}")))
}

fn answer(mut r: Request, state: &Mutex<State>, lib: &Arc<Library>, (port, boards_port): (u16, u16)) {
    let head = |k: &str, v: &str| Header::from_bytes(k, v).unwrap();
    let result = if !from_this_page(&r, port) {
        Err("Open the encoder from its own address.".into())
    } else {
        // A panic in one odd file must not lock everyone out of the app.
        std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| route(&mut r, state, lib, boards_port)))
            .unwrap_or_else(|_| Err("Something went wrong with that file. Please report it with the file if you can.".into()))
    };
    let (code, kind, body, save) = match result {
        Ok(Reply::Json(v)) => (200, "application/json", v.to_string().into_bytes(), None),
        Ok(Reply::Data(k, d)) => (200, k, d, None),
        Ok(Reply::Film(d)) => {
            // Plays for as long as the page is open, so it gets a thread of its own.
            let res = Response::new(200.into(), vec![head("Content-Type", "application/octet-stream"), head("Cache-Control", "no-store")], d, None, None);
            std::thread::spawn(move || r.respond(res));
            return;
        }
        Ok(Reply::File(path, name, kind)) => match std::fs::File::open(path) {
            Ok(f) => {
                let size = f.metadata().map_or(0, |m| m.len() as usize);
                let plain: String = name.chars().map(|c| if c.is_ascii() && c != '"' { c } else { '_' }).collect();
                let whole: String = name.bytes().map(|b| if b.is_ascii_alphanumeric() { (b as char).to_string() } else { format!("%{b:02X}") }).collect();
                let res = Response::new(200.into(), vec![head("Content-Type", kind), head("Cache-Control", "no-store"), head("Content-Disposition", &format!("attachment; filename=\"{plain}\"; filename*=UTF-8''{whole}"))], f, Some(size), None);
                std::thread::spawn(move || r.respond(res.with_chunked_threshold(usize::MAX)));
                return;
            }
            Err(_) => (400, "application/json", json!({ "error": "That file is no longer in the Library." }).to_string().into_bytes(), None),
        },
        Ok(Reply::Save(name, d)) => (200, "application/octet-stream", d, Some(name)),
        Err(e) => (400, "application/json", json!({ "error": e }).to_string().into_bytes(), None),
    };
    let mut res = Response::new(code.into(), vec![head("Content-Type", kind), head("Cache-Control", "no-store"), head("X-Content-Type-Options", "nosniff")], Cursor::new(body.clone()), Some(body.len()), None);
    if let Some(n) = save {
        res.add_header(head("Content-Disposition", &format!("attachment; filename=\"{n}\"")));
    }
    let _ = r.respond(res);
}

fn body(r: &mut Request) -> Result<Vec<u8>> {
    let mut b = Vec::new();
    r.as_reader().take(BIGGEST_UPLOAD as u64 + 1).read_to_end(&mut b).map_err(|e| e.to_string())?;
    if b.len() > BIGGEST_UPLOAD { Err("That file is over 500 MB. Trim it first.".into()) } else { Ok(b) }
}

fn parse<T: for<'a> Deserialize<'a>>(b: &[u8]) -> Result<T> {
    serde_json::from_slice(b).map_err(|e| format!("One of the settings is not right: {e}"))
}

pub fn query(url: &str) -> HashMap<String, String> {
    let plain = |s: &str| {
        let b = s.as_bytes();
        let mut out = Vec::new();
        let mut i = 0;
        while i < b.len() {
            match s.get(i + 1..i + 3).filter(|_| b[i] == b'%').and_then(|h| u8::from_str_radix(h, 16).ok()) {
                Some(v) => { out.push(v); i += 3 }
                None => { out.push(b[i]); i += 1 }
            }
        }
        String::from_utf8_lossy(&out).into_owned()
    };
    url.split_once('?').map_or("", |u| u.1).split('&').filter_map(|p| p.split_once('=')).map(|(k, v)| (k.into(), plain(v))).collect()
}

#[derive(Deserialize)]
struct Make {
    settings: Settings,
    board: Board,
}

#[derive(Deserialize)]
struct EditIcon {
    name: String,
    widgets: String,
}

fn route(r: &mut Request, state: &Mutex<State>, lib: &Arc<Library>, boards_port: u16) -> Result<Reply> {
    let url = r.url().to_string();
    let q = query(&url);
    let path = url.split('?').next().unwrap_or("").to_string();
    let get = *r.method() == Method::Get;
    if let Some(what) = path.strip_prefix("/api/library") {
        return films(r, lib, get, what, &q);
    }
    let sent = if get { vec![] } else { body(r)? };
    let mut guard = state.lock().unwrap_or_else(|e| e.into_inner());
    let s = &mut *guard;
    let number = |k: &str| q.get(k).and_then(|v| v.parse::<usize>().ok());
    let file_name = |k: &str| export::c_name(q.get(k).map_or("animation", |n| if n.is_empty() { "animation" } else { n }));
    let made = |s: &State| s.made.clone().ok_or("Add an animation first.".to_string());

    match (get, path.as_str()) {
        (true, "/") => Ok(Reply::Data("text/html; charset=utf-8", PAGE.into())),
        (true, "/api/start") => Ok(Reply::Json(json!({ "boards": pipeline::boards(), "version": env!("CARGO_PKG_VERSION"), "pack": listing(s) }))),

        // Files arrive one at a time; "first" clears the last set and "last" opens the new one.
        (false, "/api/source") => {
            if q.contains_key("first") {
                s.files.drain(..).for_each(|f| { let _ = std::fs::remove_file(f); });
                (s.source, s.made) = (None, None);
            }
            let given = q.get("name").cloned().unwrap_or_default();
            let clean: String = given.chars().map(|c| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '_' }).collect();
            let at = s.temp.join(format!("{:04}", s.files.len()));
            make_dir(&at)?;
            let at = at.join(if clean.starts_with('.') || clean.is_empty() { format!("file{clean}") } else { clean });
            std::fs::write(&at, &sent).map_err(|e| format!("could not store the file: {e}"))?;
            s.files.push(at);
            if !q.contains_key("last") {
                return Ok(Reply::Json(json!({})));
            }
            let src = Source::open(&s.files)?;
            let about = src.about();
            s.source = Some(src);
            Ok(Reply::Json(json!(about)))
        }
        (true, "/api/source.png") => {
            let src = s.source.as_ref().ok_or("Add an animation first.")?;
            let p = src.glance(q.get("t").and_then(|t| t.parse().ok()).filter(|t: &f32| t.is_finite()).unwrap_or(0.0))?;
            Ok(Reply::Data("image/png", png(&p)?))
        }
        (false, "/api/make") => {
            s.made = None;
            let m: Make = parse(&sent)?;
            let src = s.source.as_ref().ok_or("Add an animation first.")?;
            let (file, report) = pipeline::build(src.frames(&m.settings)?, &m.settings, &m.board)?;
            s.made = Some(file);
            Ok(Reply::Json(json!(report)))
        }
        (true, "/api/made.raw") => Ok(Reply::Data("application/octet-stream", export::raw(&made(s)?)?)),
        (true, "/api/save.lva") => Ok(Reply::Save(format!("{}.lva", file_name("name")), made(s)?)),
        (true, "/api/save.gif") => Ok(Reply::Save(format!("{}.gif", file_name("name")), export::gif(&made(s)?)?)),
        (true, "/api/save.png") => {
            let (png, cols, rows) = export::sheet(&made(s)?)?;
            Ok(Reply::Save(format!("{}_{cols}x{rows}.png", file_name("name")), png))
        }

        (false, "/api/pack/add") => {
            let lva = made(s)?;
            s.pack.add(q.get("name").map_or("animation", |n| if n.trim().is_empty() { "animation" } else { n }), "", lva)?;
            keep(s)
        }
        (false, "/api/pack/open") => {
            if sent.starts_with(b"LVA1") {
                s.pack.add(q.get("name").map_or("animation", |n| n.trim_end_matches(".lva")), "", sent)?;
            } else {
                let p = Pack::open(&sent)?;
                if s.pack.icons.is_empty() {
                    s.pack.about = p.about;
                }
                for i in p.icons {
                    s.pack.add(&i.name, &i.widgets, i.lva)?;
                }
            }
            keep(s)
        }
        (false, "/api/pack/about") => {
            s.pack.about = parse::<About>(&sent)?;
            keep(s)
        }
        (false, "/api/pack/edit") => {
            let e: EditIcon = parse(&sent)?;
            let at = number("i").filter(|i| *i < s.pack.icons.len()).ok_or("That animation is no longer in the pack.")?;
            let name = export::c_name(&e.name);
            if s.pack.icons.iter().enumerate().any(|(i, o)| i != at && o.name.eq_ignore_ascii_case(&name)) {
                return Err(format!("Another animation is already called {name}."));
            }
            s.pack.icons[at].name = name;
            s.pack.icons[at].widgets = e.widgets;
            keep(s)
        }
        (false, "/api/pack/remove") => {
            let at = number("i").filter(|i| *i < s.pack.icons.len()).ok_or("That animation is no longer in the pack.")?;
            s.pack.icons.remove(at);
            keep(s)
        }
        (true, "/api/pack/icon.raw") => {
            let i = number("i").and_then(|i| s.pack.icons.get(i)).ok_or("That animation is no longer in the pack.")?;
            Ok(Reply::Data("application/octet-stream", export::raw(&i.lva)?))
        }
        (true, "/api/pack/save.zip") => {
            if s.pack.icons.is_empty() {
                return Err("Add at least one animation to the pack first.".into());
            }
            let name = if s.pack.about.name.trim().is_empty() { "Icon_Pack".into() } else { export::c_name(&s.pack.about.name) };
            Ok(Reply::Save(format!("{name}.zip"), s.pack.save()?))
        }
        (true, "/api/pack/my_animations.cpp") => {
            let prefix = q.get("prefix").filter(|p| !p.trim().is_empty()).map_or("ui", |p| p);
            let pin = |k: &str| q.get(k).and_then(|v| v.parse().ok()).unwrap_or(-1);
            let film = q.get("panel").filter(|p| !p.trim().is_empty()).map(|p| export::Player { panel: p, code: lib.code(), computer: q.get("computer").map_or("", |c| c.trim()), port: boards_port, pins: [pin("bclk"), pin("lrclk"), pin("din")] });
            Ok(Reply::Save("my_animations.cpp".into(), export::c_file(&s.pack.items(), film.as_ref(), prefix, !q.contains_key("own_loop"))?.into()))
        }
        (true, "/api/pack/animations.h") => Ok(Reply::Save("animations.h".into(), export::c_header(&s.pack.items())?.into())),
        _ => Err("There is nothing at that address.".into()),
    }
}

#[derive(Deserialize)]
#[serde(default, deny_unknown_fields)]
#[derive(Default)]
struct Ask {
    id: String,
    /// For things done to many at once
    ids: Vec<String>,
    name: String,
    source: String,
    order: String,
    look: Look,
    music: Music,
}

fn films(r: &mut Request, lib: &Arc<Library>, get: bool, what: &str, q: &HashMap<String, String>) -> Result<Reply> {
    if get {
        if let Some(id) = what.strip_prefix("/still/") {
            return Ok(Reply::Data("image/jpeg", lib.still(id)?));
        }
        if let Some(id) = what.strip_prefix("/save/") {
            let (path, _, name) = lib.finished(id)?;
            let kind = match name.rsplit('.').next() { Some("flac") => "audio/flac", Some("mp3") => "audio/mpeg", Some("wav") => "audio/wav", _ => "application/octet-stream" };
            return Ok(Reply::File(path, name, kind));
        }
        if let Some(id) = what.strip_prefix("/stream/") {
            if let Some((link, look)) = lib.camera(id) {
                let (out, mut into) = std::io::pipe().map_err(|e| e.to_string())?;
                std::thread::spawn(move || film::watch(&link, &look, |d| into.write_all(d).is_ok()));
                return Ok(Reply::Film(Box::new(out)));
            }
            return Ok(Reply::Film(lib.play(id, q.get("ms").and_then(|v| v.parse().ok()))?));
        }
        return Ok(Reply::Json(lib.listing()));
    }
    if what == "/upload" {
        // Films are far too big to hold in memory, so they go straight to disk.
        let look: Look = parse(q.get("look").map_or("{}", |l| l).as_bytes())?;
        look.check()?;
        let music = q.get("music").map(|m| parse::<Music>(m.as_bytes())).transpose()?;
        let to = lib.upload();
        let got = std::fs::File::create(&to).and_then(|mut f| std::io::copy(r.as_reader(), &mut f));
        let whole = r.body_length().is_none_or(|n| got.as_ref().is_ok_and(|g| *g == n as u64));
        let added = match got {
            Ok(_) if whole && music.is_some() => lib.add_music(q.get("name").map(|s| s.as_str()), &to.to_string_lossy(), true, music.unwrap()),
            Ok(_) if whole => lib.add(q.get("name").map(|s| s.as_str()), &to.to_string_lossy(), true, look),
            Ok(_) => Err("The file did not arrive whole. Try again.".into()),
            Err(e) => Err(format!("The file could not be stored: {e}")),
        };
        if added.is_err() {
            let _ = std::fs::remove_file(&to);
        }
        added?;
        return Ok(Reply::Json(lib.listing()));
    }
    let a: Ask = parse(&body(r)?)?;
    match what {
        "/look" => return Ok(Reply::Json(json!(library::look_at(&a.source)?))),
        "/add" => lib.add(Some(&a.name), &a.source, false, a.look)?,
        "/camera" => lib.add_camera(&a.name, &a.source, a.look)?,
        "/folder" => lib.watch_folder(&a.source, a.look)?,
        "/rename" => lib.rename(&a.id, &a.name)?,
        "/remove" => a.ids.iter().chain((!a.id.is_empty()).then_some(&a.id)).try_for_each(|id| lib.remove(id))?,
        "/music" => lib.add_music(None, &a.source, false, a.music)?,
        "/copy" => lib.copy(a.ids, &a.source)?,
        "/order" => lib.order(&a.id, &a.order)?,
        _ => return Err("There is nothing at that address.".into()),
    }
    Ok(Reply::Json(lib.listing()))
}

/// Saves the pack after every change, so closing the app loses nothing.
fn keep(s: &State) -> Result<Reply> {
    make_dir(&s.saved_pack.parent().unwrap().to_path_buf())?;
    let part = s.saved_pack.with_extension("part");
    std::fs::write(&part, s.pack.save()?).and_then(|_| std::fs::rename(&part, &s.saved_pack))
        .map_err(|e| format!("The pack changed, but it could not be saved for next time: {e}"))?;
    Ok(Reply::Json(listing(s)))
}

fn listing(s: &State) -> Value {
    let icons: Vec<_> = s.pack.icons.iter().filter_map(|i| {
        let c = codec::decode(&i.lva).ok()?;
        Some(json!({ "name": i.name, "widgets": i.widgets, "bytes": i.lva.len(), "ram": codec::ram_needed(&i.lva), "w": c.w, "h": c.h, "frames": c.frames.len(), "frame_ms": c.frame_ms, "looped": c.looped }))
    }).collect();
    json!({ "about": s.pack.about, "icons": icons })
}

fn png(p: &lva_engine::picture::Picture) -> Result<Vec<u8>> {
    use image::ImageEncoder;
    let mut out = Vec::new();
    image::codecs::png::PngEncoder::new(&mut out)
        .write_image(&p.px, p.w as u32, p.h as u32, image::ExtendedColorType::Rgba8).map_err(|e| e.to_string())?;
    Ok(out)
}
