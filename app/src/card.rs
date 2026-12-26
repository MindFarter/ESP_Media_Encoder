//! Finds SD cards in this computer and copies finished files to them.

use lva_engine::Result;
use serde::Serialize;
use std::io::{ErrorKind, Read, Write};
use std::path::{Path, PathBuf};

#[derive(Serialize)]
pub struct Card {
    pub path: String,
    pub name: String,
    pub problem: Option<&'static str>,
}

/// Cards and sticks that are plugged in now.
pub fn list() -> Vec<Card> {
    from_mounts(&std::fs::read_to_string("/proc/mounts").unwrap_or_default())
}

fn from_mounts(text: &str) -> Vec<Card> {
    text.lines().filter_map(|l| {
        let mut w = l.split(' ').skip(1);
        let (place, kind) = (w.next()?.replace("\\040", " "), w.next()?);
        if !place.starts_with("/media/") && !place.starts_with("/run/media/") {
            return None;
        }
        let problem = match kind {
            "vfat" | "msdos" => None,
            "exfat" => Some("This card is formatted as exFAT, which ESP32 boards cannot read. Format it as FAT32 (this erases it)."),
            _ => Some("ESP32 boards can only read cards formatted as FAT32."),
        };
        Some(Card { name: place.rsplit('/').next()?.into(), path: place, problem })
    }).collect()
}

/// Copies files into folders on the card. Nothing already there is changed.
pub fn copy(files: &[(PathBuf, String, String)], card: &Path, progress: &dyn Fn(f32) -> bool) -> Result<String> {
    let size = |p: &Path| std::fs::metadata(p).map_or(0, |m| m.len());
    let all: u64 = files.iter().map(|f| size(&f.0)).sum();
    let (mut done, mut had) = (0u64, 0);
    let why = |e: std::io::Error| match e.kind() {
        ErrorKind::StorageFull => "The card is full.".to_string(),
        ErrorKind::PermissionDenied | ErrorKind::ReadOnlyFilesystem => "The card cannot be written to. Check its lock switch.".into(),
        ErrorKind::NotFound => "The card was taken out before everything was copied.".into(),
        _ => format!("The card stopped working: {e}"),
    };
    for (from, folder, name) in files {
        if !card.is_dir() {
            return Err("The card was taken out before everything was copied.".into());
        }
        let folder = card.join(folder);
        std::fs::create_dir_all(&folder).map_err(why)?;
        let (stem, kind) = name.rsplit_once('.').unwrap_or((name, ""));
        let bytes = size(from);
        // The same name with another length is somebody else's file, so this one gets a number.
        let to = (1..100).map(|n| folder.join(if n == 1 { name.clone() } else { format!("{stem} {n}.{kind}") })).find(|p| !p.exists() || size(p) == bytes)
            .ok_or("There are too many files with that name on the card.")?;
        if to.exists() {
            had += 1;
            done += bytes;
            continue;
        }
        let part = (1..100).map(|n| folder.join(if n == 1 { format!("{stem}.part") } else { format!("{stem} {n}.part") })).find(|p| !p.exists())
            .ok_or("There are too many unfinished files on the card. Delete the ones that end in .part.")?;
        let mut w = std::fs::File::create_new(&part).map_err(why)?;
        let result = (|| {
            let mut r = std::fs::File::open(from)?;
            let mut b = vec![0; 1 << 20];
            loop {
                let n = r.read(&mut b)?;
                if n == 0 {
                    break;
                }
                w.write_all(&b[..n])?;
                done += n as u64;
                if done % (8 << 20) < n as u64 {
                    w.sync_data()?; // so the progress is the card's, not this computer's memory
                }
                if !progress((done as f32 / all.max(1) as f32).min(0.999)) {
                    return Ok(false);
                }
            }
            w.sync_all()?;
            std::fs::rename(&part, &to)?;
            Ok(true)
        })();
        if !matches!(result, Ok(true)) {
            let _ = std::fs::remove_file(&part);
        }
        if !result.map_err(why)? {
            return Err("Stopped.".into());
        }
    }
    let new = files.len() - had;
    let count = |n: usize| if n == 1 { "1 file".to_string() } else { format!("{n} files") };
    Ok(format!("Copied {}{}. Eject the card before you take it out.", count(new), if had > 0 { format!(", {} already there", count(had)) } else { String::new() }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cards_are_found() {
        let c = from_mounts("/dev/sda1 / ext4 rw 0 0\n/dev/sdb1 /media/me/MY\\040CARD vfat rw 0 0\n/dev/sdc1 /run/media/me/BIG exfat rw 0 0\n");
        assert_eq!((c.len(), c[0].path.as_str(), c[0].problem.is_none(), c[1].problem.is_some()), (2, "/media/me/MY CARD", true, true));
    }

    #[test]
    fn copying_leaves_what_is_there_alone() {
        let d = std::env::temp_dir().join(format!("card-{}", std::process::id()));
        std::fs::create_dir_all(d.join("music")).unwrap();
        std::fs::write(d.join("a"), b"new song").unwrap();
        std::fs::write(d.join("music/Song.mp3"), b"mine").unwrap();
        let f = [(d.join("a"), "music".to_string(), "Song.mp3".to_string())];
        assert!(copy(&f, &d, &|_| true).unwrap().starts_with("Copied 1 file."));
        assert_eq!((std::fs::read(d.join("music/Song.mp3")).unwrap(), std::fs::read(d.join("music/Song 2.mp3")).unwrap()), (b"mine".to_vec(), b"new song".to_vec()));
        assert!(copy(&f, &d, &|_| true).unwrap().contains("1 file already there"));
        std::fs::write(d.join("a"), b"another one").unwrap();
        std::fs::write(d.join("music/Song.part"), b"mine").unwrap();
        assert!(copy(&f, &d, &|_| false).is_err());
        assert_eq!(std::fs::read_dir(d.join("music")).unwrap().count(), 3, "a stopped copy leaves nothing behind");
        assert!(copy(&f, &d, &|_| true).is_ok());
        assert_eq!((std::fs::read(d.join("music/Song.part")).unwrap(), std::fs::read(d.join("music/Song 3.mp3")).unwrap()), (b"mine".to_vec(), b"another one".to_vec()));
        std::fs::remove_dir_all(d).unwrap();
    }
}
