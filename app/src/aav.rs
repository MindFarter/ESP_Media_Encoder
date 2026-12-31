//! Opens .vav films, from Vundu_AAV. FFmpeg does not know them, so they are unpacked here and handed to it picture by picture.

use crate::film::About;
use lva_engine::Result;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::sync::mpsc::{Receiver, channel};
use vav::decoder::Decoder;
use vav::file::{self, Group, Info};

/// Memory for pictures that are waiting for their turn, in bytes.
const ROOM: usize = 1 << 30;
const DAMAGED: &str = "Part of this .vav film is damaged.";

pub fn is(source: &str) -> bool {
    let mut b = [0; 4];
    File::open(source).and_then(|mut f| f.read_exact(&mut b)).is_ok() && &b == b"VAV1"
}

pub struct Film {
    pub info: Info,
    groups: Vec<Group>,
    bytes: u64,
}

fn part(f: &mut File, at: u64, size: usize) -> Result<Vec<u8>> {
    let mut d = vec![0; size];
    f.seek(SeekFrom::Start(at)).and_then(|_| f.read_exact(&mut d)).map_err(|_| "The end of this .vav film is missing.")?;
    Ok(d)
}

pub fn open(source: &str) -> Result<Film> {
    let mut f = File::open(source).map_err(|e| e.to_string())?;
    let bytes = f.metadata().map_err(|e| e.to_string())?.len();
    let info = Info::read(&part(&mut f, 0, file::HEAD)?)?;
    let size = file::index_size(part(&mut f, info.index_at, 8)?[..].try_into().unwrap()).filter(|n| *n as u64 <= bytes).ok_or(DAMAGED)?;
    let groups = file::read_index(&part(&mut f, info.index_at, size)?)?;
    let sound = info.sound_at.checked_add(info.sound_size).is_some_and(|end| end <= bytes);
    if !sound || groups.is_empty() || groups.iter().any(|g| g.count > 4096 || g.at.checked_add(g.size as u64).is_none_or(|end| end > bytes)) {
        return Err(DAMAGED.into());
    }
    Ok(Film { info, groups, bytes })
}

impl Film {
    fn rate(&self) -> f64 {
        self.info.rate.0 as f64 / self.info.rate.1 as f64
    }

    pub fn about(&self) -> About {
        let i = &self.info;
        About { seconds: (i.pictures as f64 / self.rate()) as f32, bytes: self.bytes, w: i.w as usize, h: i.h as usize, sound: i.sound_size > 0, mp4: false }
    }

    /// How FFmpeg reads the sound, which is an ordinary music file inside the film.
    pub fn sound(&self, source: &str) -> Vec<String> {
        let (from, to) = (self.info.sound_at, self.info.sound_at + self.info.sound_size);
        ["-protocol_whitelist", "file,subfile", "-i", &format!("subfile,,start,{from},end,{to},,:file:{source}")].map(String::from).to_vec()
    }

    /// What the colours mean. FFmpeg cannot see that in the pictures alone.
    pub fn colours(&self) -> &'static str {
        match self.info.colour {
            file::PLAIN => "setparams=range=tv:colorspace=bt709:color_primaries=bt709:color_trc=bt709,",
            file::HDR_PQ => "setparams=range=tv:colorspace=bt2020nc:color_primaries=bt2020:color_trc=smpte2084,zscale=t=linear:npl=203,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv,format=yuv444p,",
            _ => "setparams=range=tv:colorspace=bt2020nc:color_primaries=bt2020:color_trc=arib-std-b67,zscale=t=linear:npl=203,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv,format=yuv444p,",
        }
    }

    fn unpack(&self, source: &str, g: &Group, mut send: impl FnMut(Vec<u8>) -> bool) -> Result<()> {
        let (w, h) = (self.info.w as usize, self.info.h as usize);
        let deep = self.info.colour != file::PLAIN;
        let data = part(&mut File::open(source).map_err(|e| e.to_string())?, g.at, g.size as usize)?;
        if file::crc(&data) != g.check {
            return Err(DAMAGED.into());
        }
        let mut d = Decoder::new(w, h);
        for p in file::pictures(&data) {
            d.decode(p).map_err(|_| DAMAGED)?;
            while let Some(f) = d.next() {
                let mut px = vec![0; w * h * 3 / 2 * (1 + deep as usize)];
                if deep { f.show_deep(w, h, &mut px) } else { f.show(w, h, &mut px) }
                if !send(px) {
                    return Ok(());
                }
            }
        }
        Ok(())
    }

    /// Writes every picture from `seconds` on as Y4M, until the reader has had enough. Groups do not need each other, so each core takes one.
    pub fn write(&self, source: &str, seconds: f32, mut to: impl Write) -> Result<()> {
        let i = &self.info;
        let deep = i.colour != file::PLAIN;
        if writeln!(to, "YUV4MPEG2 W{} H{} F{}:{} Ip A1:1 {}", i.w, i.h, i.rate.0, i.rate.1, if deep { "C420p10 XYSCSS=420P10" } else { "C420mpeg2" }).is_err() {
            return Ok(());
        }
        let first = (seconds as f64 * self.rate()) as u32;
        let groups = &self.groups[self.groups.iter().rposition(|g| g.first <= first).unwrap_or(0)..];
        let most = groups.iter().map(|g| g.count as usize).max().unwrap_or(1).max(1);
        let room = ROOM / (most * i.w as usize * i.h as usize * 3 / 2 * (1 + deep as usize));
        let cores = std::thread::available_parallelism().map_or(4, |n| n.get());
        std::thread::scope(|s| {
            let begin = |g| {
                let (tx, rx) = channel();
                (rx, s.spawn(move || self.unpack(source, g, |p| tx.send(p).is_ok())))
            };
            let mut left = groups.iter();
            let mut busy: std::collections::VecDeque<(Receiver<Vec<u8>>, _)> = left.by_ref().take(room.clamp(1, cores)).map(begin).collect();
            while let Some((pictures, thread)) = busy.pop_front() {
                for p in pictures {
                    if to.write_all(b"FRAME\n").and_then(|_| to.write_all(&p)).is_err() {
                        return Ok(());
                    }
                }
                thread.join().map_err(|_| DAMAGED)??;
                busy.extend(left.next().map(begin));
            }
            Ok(())
        })
    }
}
