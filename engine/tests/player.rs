//! The C player on the board must show exactly what the Rust encoder promised.

use lva_engine::codec::{decode, encode_best, method, ram_needed, Clip, Effort};
use std::process::Command;

fn clip(w: usize, h: usize, colours: usize) -> Clip {
    let palette = (0..colours).map(|i| [i as u8, 90, 7, 255]).collect();
    let mut seed = 7u32;
    let mut rnd = || { seed = seed.wrapping_mul(1664525).wrapping_add(1013904223); (seed >> 16) as usize };
    let back: Vec<u8> = (0..w * h).map(|i| if i / w % 5 < 2 { (rnd() % colours) as u8 } else { 0 }).collect();
    let frames = (0..15usize).map(|f| (0..w * h).map(|i| {
        let (x, y) = (i % w, i / w);
        let up = (f % 5) * 3;
        if x >= f * 2 && x < f * 2 + 9 && y > 2 { (colours - 1) as u8 } else { back[(y + up) % h * w + (x + f * 5) % w] }
    }).collect()).collect();
    Clip { w, h, frame_ms: 83, looped: true, palette, frames }
}

#[test]
fn board_player_matches_and_survives_damage() {
    let dir = std::env::temp_dir().join(format!("lva-player-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let here = env!("CARGO_MANIFEST_DIR");
    let exe = dir.join("player");
    let ok = Command::new("cc")
        .args(["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-o"])
        .arg(&exe).arg(format!("{here}/tests/player.c")).arg(format!("{here}/../player/lva_decoder.c"))
        .status().expect("this test needs a C compiler (gcc)").success();
    assert!(ok, "the player did not compile");
    let mut used = Vec::new();
    for (w, h, colours) in [(255, 9, 3), (128, 65, 200), (1, 1, 2), (10, 10, 16), (50, 50, 16), (33, 47, 60), (240, 135, 256)] {
        let c = clip(w, h, colours);
        for effort in [Effort::Smallest, Effort::Fastest] {
        let file = encode_best(&c, effort).unwrap();
        used.push(method(&file));
        assert!(decode(&file).unwrap() == c);
        let (a, b) = (dir.join("a.lva"), dir.join("a.raw"));
        std::fs::write(&a, &file).unwrap();
        let r = Command::new(&exe).args([&a, &b]).output().unwrap();
        assert!(r.status.success(), "{w}x{h}: {}", String::from_utf8_lossy(&r.stderr));
        assert!(std::fs::read(&b).unwrap() == [c.frames.concat(), c.frames.concat()].concat(), "{w}x{h} differs");
        // The app's memory figure is the player's own, plus the colour list and its state.
        let work: usize = String::from_utf8(r.stdout).unwrap().trim().parse().unwrap();
        assert_eq!(ram_needed(&file), work + 1024 + 160);
        }
    }
    assert!(used.contains(&1) && used.contains(&2), "both methods must be tested");
    std::fs::remove_dir_all(dir).unwrap();
}
