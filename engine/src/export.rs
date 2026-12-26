//! Writes the one file people drop into an LCD Wizard project, plus GIF and spritesheet copies.

use crate::codec::{decode, Clip};
use crate::Result;
use image::{codecs::gif::{GifEncoder, Repeat}, Delay, Frame, ImageEncoder, RgbaImage};
use std::fmt::Write;

const PLAYER: [&str; 4] = [
    include_str!("../../player/lva.h"),
    include_str!("../../player/lva_decoder.c"),
    include_str!("../../player/lv_lva.h"),
    include_str!("../../player/lv_lva.c"),
];

const FILM_PLAYER: [&str; 4] = [
    include_str!("../../player/lvv.h"),
    include_str!("../../player/lvv_decoder.c"),
    include_str!("../../player/lvv_player.h"),
    include_str!("../../player/lvv_player.c"),
];

/// Where films play on the board, and how it reaches the Library.
pub struct Player<'a> {
    pub panel: &'a str,
    pub code: String,
    /// The computer's address, only for networks where the board cannot find it.
    pub computer: &'a str,
    pub port: u16,
    /// The sound chip's BCLK, LRCLK and DIN. -1 when there is none.
    pub pins: [i32; 3],
}

pub struct Item<'a> {
    pub name: &'a str,
    /// Inspector names of the widgets to put it on, separated by commas. May be empty.
    pub widgets: &'a str,
    pub lva: &'a [u8],
}

/// Letters, digits and underscores only, so it is always safe to use in C.
pub fn c_name(s: &str) -> String {
    let mut out: String = s.trim().chars().map(|c| if c.is_ascii_alphanumeric() { c } else { '_' }).collect();
    if out.is_empty() || out.starts_with(|c: char| c.is_ascii_digit()) {
        out.insert(0, '_');
    }
    out
}

/// `prefix` is LCD Wizard's code prefix, normally "ui". With `hooks` the file runs by itself;
/// without, the person calls `lva_animations()` from their own `user_loop()`.
/// Animations with no widget are left out, so they take no space on the board.
pub fn c_file(items: &[Item], film: Option<&Player>, prefix: &str, hooks: bool) -> Result<String> {
    let items: Vec<&Item> = items.iter().filter(|i| i.widgets.split(',').any(|w| !w.trim().is_empty())).collect();
    if let Some(f) = film {
        // ESP32 pins only; and an odd code must never end up inside the C text.
        let pins = f.pins.iter().all(|p| (0..=54).contains(p)) || f.pins == [-1; 3];
        if !pins || (f.pins[0] >= 0 && (f.pins[0] == f.pins[1] || f.pins[1] == f.pins[2] || f.pins[0] == f.pins[2])) {
            return Err("Give all three sound pins, each one different, or leave all three empty for no sound.".into());
        }
        if f.code.is_empty() || !f.code.chars().all(|c| c.is_ascii_hexdigit()) {
            return Err("The board code is not right.".into());
        }
        if !f.computer.is_empty() && f.computer.parse::<std::net::Ipv4Addr>().is_err() {
            return Err("The computer's address must look like 192.168.1.20, or be left empty.".into());
        }
    }
    if items.is_empty() && film.is_none() {
        return Err("Type the name of the widget each animation belongs to.".into());
    }
    let prefix = c_name(prefix);
    let mut out = String::from(
        "/* Made by ESP32_Media_Encoder. https://github.com/MindFarter/ESP32_Media_Encoder\n\
         \x20* Put this file beside the .ino of your LCD Wizard project (LVGL 9).\n\
         \x20* In LCD Wizard: File > Project settings > Your own code > My own code: setup and loop hooks.\n\
         \x20* You do not need to edit it: export it again to change the animations.\n\
         \x20* On ESP-IDF, name it my_animations.c and put it in main/src/.\n\x20*/\n\n",
    );
    let icons: &[&str] = if items.is_empty() { &[] } else { &PLAYER };
    let films: &[&str] = if film.is_some() { &FILM_PLAYER } else { &[] };
    if film.is_some_and(|f| f.pins[0] < 0) {
        out.push_str("#define LVV_NO_SOUND\n\n");
    }
    for part in icons.iter().chain(films) {
        out.extend(part.lines().filter(|l| !l.starts_with("#include \"l")).flat_map(|l| [l, "\n"]));
        out.push('\n');
    }
    let mut names: Vec<String> = Vec::new();
    let mut puts: Vec<(String, usize)> = Vec::new();
    for (i, item) in items.iter().enumerate() {
        array(&mut out, item, &mut names)?;
        for w in item.widgets.split(',').map(str::trim).filter(|w| !w.is_empty()) {
            let w = c_name(w);
            if puts.iter().any(|p| p.0 == w) {
                return Err(format!("The widget \"{w}\" has two animations. Give each one its own widget."));
            }
            puts.push((w, i));
        }
    }
    let slots = if puts.is_empty() { String::new() } else { format!("static lv_lva_slot_t lva_slots[{}];\n\n", puts.len()) };
    write!(out, "/* ---- Your widgets ---- */\n\
        #if __has_include(\"src/{prefix}/{prefix}.h\")\n#include \"src/{prefix}/{prefix}.h\"\n#else\n#include \"{prefix}/{prefix}.h\"\n#endif\n\n\
        {slots}\
        /* Adds each animation when its screen is built, and again if the screen is rebuilt. */\n\
        void lva_animations(void)\n{{\n").unwrap();
    for (n, (w, i)) in puts.iter().enumerate() {
        writeln!(out, "    lv_lva_attach(&lva_slots[{n}], {prefix}_{w}, lva_{0}, sizeof(lva_{0}));", names[*i]).unwrap();
    }
    if let Some(f) = film {
        let ([bclk, lrclk, din], code, port, panel) = (f.pins, &f.code, f.port, c_name(f.panel));
        writeln!(out, "    static const lvv_player_setup_t film = {{ \"{code}\", \"{}\", {port}, {bclk}, {lrclk}, {din} }};\n    lvv_player_run({prefix}_{panel}, &film);", f.computer).unwrap();
    }
    out.push_str("}\n");
    if hooks {
        out.push_str("\nvoid user_loop(void)\n{\n    lva_animations();\n}\n");
    }
    Ok(out)
}

fn array(out: &mut String, item: &Item, names: &mut Vec<String>) -> Result<()> {
    decode(item.lva)?;
    let mut name = c_name(item.name);
    while names.contains(&name) {
        name.push_str("_2");
    }
    write!(out, "/* {name}: {0} bytes */\nstatic const uint8_t lva_{name}[{0}] = {{", item.lva.len()).unwrap();
    for (n, b) in item.lva.iter().enumerate() {
        out.push_str(if n % 24 == 0 { "\n" } else { "" });
        write!(out, "{b},").unwrap();
    }
    out.push_str("\n};\n\n");
    names.push(name);
    Ok(())
}

/// Just the animations as C arrays, for LVGL 9 projects that use the player as a library.
pub fn c_header(items: &[Item]) -> Result<String> {
    if items.is_empty() {
        return Err("Add at least one animation first.".into());
    }
    let mut out = format!(
        "/* Made by ESP32_Media_Encoder. Copy the player folder into your project too, then:\n\
         \x20*   lv_lva_create(parent, lva_{0}, sizeof(lva_{0}));\n\x20*/\n#pragma once\n#include \"lv_lva.h\"\n\n", c_name(items[0].name));
    let mut names = Vec::new();
    for i in items {
        array(&mut out, i, &mut names)?;
    }
    Ok(out)
}

fn rgba(c: &Clip, f: &[u8]) -> RgbaImage {
    let px = f.iter().flat_map(|i| c.palette[*i as usize]).collect();
    RgbaImage::from_raw(c.w as u32, c.h as u32, px).unwrap()
}

/// Every frame as raw RGBA, one after the other, exactly as the board will show it.
pub fn raw(lva: &[u8]) -> Result<Vec<u8>> {
    let c = decode(lva)?;
    Ok(c.frames.iter().flat_map(|f| rgba(&c, f).into_raw()).collect())
}

pub fn gif(lva: &[u8]) -> Result<Vec<u8>> {
    let c = decode(lva)?;
    let mut out = Vec::new();
    {
        let mut g = GifEncoder::new(&mut out);
        g.set_repeat(if c.looped { Repeat::Infinite } else { Repeat::Finite(0) }).map_err(|e| e.to_string())?;
        for f in &c.frames {
            let mut img = rgba(&c, f);
            // GIF has no part see-through pixels.
            img.pixels_mut().for_each(|p| if p[3] < 128 { p.0 = [0; 4] } else { p[3] = 255 });
            let f = Frame::from_parts(img, 0, 0, Delay::from_numer_denom_ms(c.frame_ms as u32, 1));
            g.encode_frame(f).map_err(|e| e.to_string())?;
        }
    }
    Ok(out)
}

/// All frames in a PNG grid. Returns the PNG with its columns and rows.
pub fn sheet(lva: &[u8]) -> Result<(Vec<u8>, usize, usize)> {
    let c = decode(lva)?;
    let n = c.frames.len();
    let cols = (n as f32).sqrt().ceil() as usize;
    let rows = n.div_ceil(cols);
    let mut img = RgbaImage::new((cols * c.w) as u32, (rows * c.h) as u32);
    for (i, f) in c.frames.iter().enumerate() {
        image::imageops::replace(&mut img, &rgba(&c, f), (i % cols * c.w) as i64, (i / cols * c.h) as i64);
    }
    let mut out = Vec::new();
    image::codecs::png::PngEncoder::new(&mut out)
        .write_image(&img, img.width(), img.height(), image::ExtendedColorType::Rgba8).map_err(|e| e.to_string())?;
    Ok((out, cols, rows))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::codec::encode_best;

    fn lva() -> Vec<u8> {
        encode_best(&Clip { w: 10, h: 10, frame_ms: 83, looped: true, palette: vec![[0; 4], [255, 9, 9, 255]],
            frames: (0..5).map(|f| (0..100).map(|i| (i % 10 == f) as u8).collect()).collect() }, Default::default()).unwrap()
    }

    #[test]
    fn names_cannot_break_out_of_the_code() {
        let l = lva();
        let c = c_file(&[Item { name: "a*/ int x; /*", widgets: "Worker; evil(), 2nd", lva: &l }], None, "ui", true).unwrap();
        assert!(c.contains("ui_Worker__evil__,") && c.contains("ui__2nd,") && !c.contains("evil()"));
        assert!(c_file(&[Item { name: "a", widgets: "W, W", lva: &l }], None, "ui", true).is_err());
        assert!(c_file(&[Item { name: "a", widgets: "", lva: &l }], None, "ui", true).is_err());
    }

    #[test]
    fn copies_open_again() {
        let l = lva();
        assert_eq!(crate::picture::open(&gif(&l).unwrap()).unwrap().len(), 5);
        let (png, cols, rows) = sheet(&l).unwrap();
        let p = &crate::picture::open(&png).unwrap()[0].0;
        assert_eq!((cols, rows, p.w, p.h), (3, 2, 30, 20));
        assert_eq!(crate::pipeline::cut_sheet(p, [3, 2]).unwrap().len(), 5);
    }
}
