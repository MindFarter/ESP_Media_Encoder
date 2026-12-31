//! The board's film decoder must show exactly what the encoder believes it shows.

use lva_engine::film::{self, header, record, Encoder, Head, Quality, Sound, Yuv};
use std::process::Command;

/// A busy scene that pans up and across, with noise, a still half, and a cut to something new.
fn picture(w: usize, h: usize, t: usize) -> Vec<u8> {
    let mut seed = t as u32 * 77 + 5;
    let mut noise = || { seed = seed.wrapping_mul(1664525).wrapping_add(1013904223); (seed >> 28) as f32 };
    let cut = (t / 14) as f32 * 40.0;
    let mut out = vec![0u8; w * h * 3 / 2];
    for y in 0..h {
        for x in 0..w {
            let (px, py) = if x < w / 2 { (x as f32, y as f32) } else { ((x + t * 4) as f32, (y + t * 3) as f32) };
            let v = 120.0 + cut + 70.0 * (px * 0.31 + cut).sin() * (py * 0.23).cos() + if y < 32 { noise() * 3.0 } else { 0.0 };
            out[y * w + x] = v.clamp(0.0, 255.0) as u8;
        }
    }
    for i in 0..w * h / 4 {
        out[w * h + i] = if i % (w / 2) < 8 { (i * 3 + t * 40) as u8 } else { 90 + cut as u8 };
        out[w * h * 5 / 4 + i] = if i % (w / 2) < 8 { (i * 5 + t * 90) as u8 } else { 170 - cut as u8 };
    }
    out
}

#[test]
fn board_shows_what_the_encoder_planned() {
    let dir = std::env::temp_dir().join(format!("lvv-film-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let here = env!("CARGO_MANIFEST_DIR");
    let exe = dir.join("film");
    let ok = Command::new("cc")
        .args(["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o"])
        .arg(&exe).arg(format!("{here}/tests/film.c")).arg(format!("{here}/../player/lvv_decoder.c"))
        .status().expect("this test needs a C compiler (gcc)").success();
    assert!(ok, "the film decoder did not compile");
    for (w, h, quality) in [(16, 16, Quality::Best), (320, 176, Quality::Balanced), (128, 240, Quality::Small)] {
        let mut e = Encoder::new(w, h, 66.0, quality);
        e.follow_board();
        let mut s = Sound::default();
        let mut file = header(&Head { w, h, frame_us: 66666, frames: 0, length_ms: 0, rate: 32000, channels: 2, live: false, index_at: 0 }, quality);
        let mut want = Vec::new();
        let mut moved = 0;
        for t in 0..40 {
            let data = picture(w, h, t);
            let (out, work) = e.frame(&Yuv::new(&data, w, h), t % 25 == 0);
            moved += work.moved;
            file.extend(record(if work.full { film::FULL } else { film::CHANGES }, t as u32 * 66, &out));
            file.extend(record(film::SOUND, t as u32 * 66, &s.encode(&vec![(t * 300) as i16; film::SAMPLES * 2])));
            want.extend(e.board().unwrap().iter().flat_map(|p| p.to_le_bytes()));
        }
        assert!(w < 100 || moved > 100, "the test must include moved blocks: {moved}");
        file.extend(record(film::END, 0, &[]));
        let (a, b) = (dir.join("a.lvv"), dir.join("a.raw"));
        std::fs::write(&a, &file).unwrap();
        let r = Command::new(&exe).args([&a, &b]).arg("400").output().unwrap();
        assert!(r.status.success(), "{w}x{h} {:?}: {}", r.status, String::from_utf8_lossy(&r.stderr));
        assert!(std::fs::read(&b).unwrap() == want, "{w}x{h} differs");
    }
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn an_enlarged_picture_has_no_mistakes_at_its_edges() {
    let here = env!("CARGO_MANIFEST_DIR");
    let exe = std::env::temp_dir().join(format!("lvv-enlarge-{}", std::process::id()));
    let ok = Command::new("cc")
        .args(["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o"])
        .arg(&exe).arg(format!("-I{here}/../player")).arg(format!("{here}/tests/enlarge.c")).arg(format!("{here}/../player/lvv_decoder.c"))
        .status().expect("this test needs a C compiler (gcc)").success();
    assert!(ok, "the enlarging test did not compile");
    let r = Command::new(&exe).output().unwrap();
    std::fs::remove_file(&exe).unwrap();
    assert!(r.status.success(), "{}", String::from_utf8_lossy(&r.stderr));
}
