//! What boards on the home network can reach: the film list, the streams and their orders. Nothing else.

use crate::film;
use crate::library::Library;
use crate::server::query;
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream, UdpSocket};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

const MOST_AT_ONCE: usize = 32;
/// A board shouts this to find the server, and gets the same word back.
const HELLO: &[u8] = b"ESP32_Media_Encoder?";

/// Opens the home network once there is something to play, and then keeps it open.
pub fn start(lib: Arc<Library>, port: u16) {
    std::thread::spawn(move || {
        while !lib.has_anything() {
            std::thread::sleep(Duration::from_secs(1));
        }
        let (tcp, udp) = match (TcpListener::bind(("0.0.0.0", port)), UdpSocket::bind(("0.0.0.0", port))) {
            (Ok(t), Ok(u)) => (t, u),
            _ => return eprintln!("Port {port} is busy, so boards cannot reach the Library. Choose another with --boards-port."),
        };
        println!("Boards on your home network can now play from the Library (port {port}).");
        std::thread::spawn(move || {
            let mut b = [0; 64];
            loop {
                match udp.recv_from(&mut b) {
                    Ok((n, from)) if &b[..n] == HELLO => { let _ = udp.send_to(b"ESP32_Media_Encoder!", from); }
                    Ok(_) => {}
                    Err(_) => std::thread::sleep(Duration::from_millis(100)),
                }
            }
        });
        let busy = Arc::new(AtomicUsize::new(0));
        for c in tcp.incoming() {
            let Ok(c) = c else {
                std::thread::sleep(Duration::from_millis(50));
                continue;
            };
            if busy.load(Ordering::Relaxed) >= MOST_AT_ONCE {
                continue;
            }
            busy.fetch_add(1, Ordering::Relaxed);
            let (lib, busy) = (lib.clone(), busy.clone());
            std::thread::spawn(move || {
                let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| answer(c, &lib)));
                busy.fetch_sub(1, Ordering::Relaxed);
            });
        }
    });
}

fn answer(mut c: TcpStream, lib: &Library) {
    // For the whole request, so sending it very slowly cannot keep boards out.
    let until = Instant::now() + Duration::from_secs(5);
    // A paused board stops reading for as long as it likes, so only give up after a long time.
    let _ = c.set_write_timeout(Some(Duration::from_secs(1800)));
    let _ = c.set_nodelay(true);
    let mut head = Vec::new();
    let mut b = [0; 512];
    while !head.windows(4).any(|w| w == b"\r\n\r\n") {
        let left = until.saturating_duration_since(Instant::now());
        if left.is_zero() || c.set_read_timeout(Some(left)).is_err() {
            return;
        }
        match c.read(&mut b) {
            Ok(n) if n > 0 && head.len() < 4096 => head.extend(&b[..n]),
            _ => return,
        }
    }
    let text = String::from_utf8_lossy(&head);
    let mut first = text.lines().next().unwrap_or("").split(' ');
    let (Some("GET"), Some(url)) = (first.next(), first.next()) else { return refuse(c, "405 Not Allowed") };
    let q = query(url);
    if q.get("code") != Some(&lib.code()) {
        // Slows down guessing.
        std::thread::sleep(Duration::from_secs(1));
        return refuse(c, "403 Forbidden");
    }
    let number = |k: &str| q.get(k).and_then(|v| v.parse::<u32>().ok());
    let path = url.split('?').next().unwrap_or("");
    if path == "/films" {
        reply(c, &lib.for_board(number("w").unwrap_or(0) as usize, number("h").unwrap_or(0) as usize));
    } else if path == "/board" {
        let id: String = q.get("id").map(|s| s.chars().filter(|c| c.is_ascii_alphanumeric()).take(12).collect()).unwrap_or_default();
        if id.is_empty() {
            return refuse(c, "400 Bad Request");
        }
        reply(c, &lib.report(&id, &q));
    } else if let Some(id) = path.strip_prefix("/stream/") {
        stream(c, lib, id, number("ms"));
    } else {
        refuse(c, "404 Not Found");
    }
}

fn refuse(mut c: TcpStream, why: &str) {
    let _ = write!(c, "HTTP/1.0 {why}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
}

fn reply(mut c: TcpStream, text: &str) {
    let _ = write!(c, "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{text}", text.len());
}

fn stream(mut c: TcpStream, lib: &Library, id: &str, ms: Option<u32>) {
    const OK: &[u8] = b"HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nConnection: close\r\n\r\n";
    if let Some((link, look)) = lib.camera(id) {
        // A camera must not wait for a board that has gone quiet.
        let _ = c.set_write_timeout(Some(Duration::from_secs(10)));
        let mut begun = false;
        let _ = film::watch(&link, &look, |d| {
            let first = begun || c.write_all(OK).is_ok();
            begun = true;
            first && c.write_all(d).is_ok()
        });
        if !begun {
            refuse(c, "503 Camera Not Answering");
        }
        return;
    }
    match lib.play(id, ms) {
        Ok(mut film) => {
            if c.write_all(OK).is_ok() {
                let _ = std::io::copy(&mut film, &mut c);
            }
        }
        Err(_) => refuse(c, "404 Not Found"),
    }
}
