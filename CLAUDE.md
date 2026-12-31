# ESP32_Media_Encoder: notes for Claude Code

Turns short 2D animations into `.lva` files for LVGL 9 on ESP32 boards. Made for LCD Wizard users by the community. It is not affiliated with LCD Wizard, and nothing here may suggest that it is. Also plays whole films (`.lvv`) on an ESP32-S3, streamed from a Library on the computer or from the SD card, and encodes music for LCD Wizard's own player. Called ESP_Video_Encoder before v0.0.4.

## Check your work

- `cargo test` runs everything except LVGL. It needs `gcc`. It compiles `player/lva_decoder.c` with memory checking, compares every frame with the Rust encoder, and tries thousands of damaged files. The player test takes about a minute.
- `cargo build --release`, then `tests/lvgl/run.sh <lvgl folder> <50x50 icon .lva> <any .lva> <240x320 opaque .lva>` plays the exported file in real LVGL. Use full paths. Run it on LVGL 9.2 and 9.4.
- `tests/library.py` makes its own test video and checks the Library, links, uploads, the watched folder, music, card copying, that the command line never ruins a file, and that nothing else is reachable from the network. Run it after any change to `lan.rs`, `library.rs`, `server.rs`, `audio.rs`, `film.rs` or `card.rs`.
- `tests/board/run.sh` plays films on a simulated ESP32-S3, over the network and from a pretend SD card. It also checks that the card is never touched without the shared lock. It needs ESP-IDF 5.4 and Espressif's QEMU; see the top of the file.
- `cargo run --release` opens the app at http://localhost:8565. People use `python3 start.py`, which runs `target/release` if it is there and `server/esp32-media-encoder` otherwise. Build that one again for each version.
- `VideoTestUI/library.py` is used by the firmware's build and by `start.py`. When the test film is made again, put its old id in `OLDER`.

## Rules

- `engine/src/smart.rs` and the "Smart frames" part of `player/lva_decoder.c` must make the same guesses in the same order. Change both together, along with `docs/FORMAT.md`.
- Both compression methods must keep playing. People will have `.lva` files and packs from older versions.
- `ram_needed()` in `engine/src/codec.rs` must match `lva_work_size()` and `lv_lva.c`. A test checks the first part.
- The player treats every file as possibly damaged. Any new value read from a file needs a limit before it is used as a position or a size.
- The player source is copied into `my_animations.cpp` by `engine/src/export.rs`. It has to compile as C99 and as C++, and lines that start with `#include "l` are left out.
- The player must not need LVGL's image widget. LCD Wizard switches off widgets a design does not use.
- `engine/src/jpeg.rs` (`unpack`, `rgb565`) and `player/lvv_decoder.c` must give exactly the same pixels, or the picture slowly goes wrong between full pictures. `engine/tests/film.rs` checks this.
- `lvv_enlarge()` must give the same picture whether it draws a part or everything, or lines appear at the edges of blocks. `engine/tests/enlarge.c` checks this.
- What the unpacker does for every pixel is marked `LVV_FAST`, so it does not run from flash. Both cores share 16 KB of cache for code, on the same wires as PSRAM. The simulator has no slow memory, so it cannot show this.
- For each piece LVGL redraws, it goes through everything on the screen, and that lives in PSRAM. Few big pieces beat many small ones: `LVV_WASTE` in `lvv_player.c`.
- LVGL calls a widget for being drawn too. Do not count every event as a touch, or the buttons never hide.
- Dark and smooth blocks (`DARK` and `SMOOTH` in `film.rs`, `FINE` in `jpeg.rs`) are only an encoder choice: the file format is the same, so boards need no update.
- In `player/lvv_player.c`, nothing on LVGL's task may wait. Sound is the clock: pictures wait for it or are skipped, never the other way round.
- The play task must rest at least one tick for every picture, or the ESP32's watchdog restarts the board.
- `lan.rs` is the only part open to the home network. Do not add anything there that changes the Library or takes a file path. Camera addresses hold passwords, so they never go to the page or to a board.
- The SD card can be on the same wires as the screen. In `lvv_player.c`, every use of the card goes between `lvv_card_take()` and `lvv_card_give()`, and LVGL's task never touches it.
- LCD Wizard's functions (`panel_bus_take`, `card_present`, `audio_stop` and so on) are declared weak, so projects without a card or music still build. Their names come from its export; check them there if LCD Wizard changes.
- `Arduino.h` has to be included before the network headers in `lvv_player.c`.
- Close our files before LCD Wizard ends the card. `lvv_player_run()` waits for that when `card_going()` is true.
- `card.rs` never replaces a file that is already on a card, not even a `.part` file.
- The command line writes beside `-o` and renames at the end (`beside()` in `main.rs`). It never replaces the original.
- A file from the watched folder is remembered as seen only when it is finished, failed or removed, or closing the app would lose it.
- In `lvv_player.c`, the ring takes its memory last and leaves room for LVGL's copy of the picture.
- `.vav` films are opened by `aav.rs` with the decoder from Vundu_AAV, pinned to one commit in `app/Cargo.toml`. When the format gets a new version, move the pin. `tests/sample.vav` is a six-second test film.
- The encoder may use the board's spare time but not more: `relax` and `owed` in `film.rs` hold it back.
- FFmpeg only gets the protocols in `film.rs` for each kind of source. Keep it that way: a playlist can name other files.
- `engine` uses no files, network or threads, so it can move into a web page later.
- People never edit code that LCD Wizard writes. `my_animations.cpp` has to work as it is.
- The page is dark, and its words are plain and short.

## Tested outside this folder

- A whole LCD Wizard export (Music2UI, ESP32-S3, SD card on the screen's wires, PCM5102A) was compiled and linked with `my_animations.cpp`, using Arduino core 3.3.11, LVGL 9.4.0 and ESP8266Audio 2.4.1. It was not run on a board.
- v0.1.1: `my_animations.cpp` with the film player compiles for the ESP32-S3 as C++, using ESP-IDF 5.4 and LVGL 9.4.0. `tests/board/run.sh` passes. VideoTestUI compiles with PlatformIO, and 12 of its 13 tests pass on a simulated board. The Wi-Fi one needs a real board.

## Tested on a real board

`VideoTestUI/` is a ready-made firmware that tests animations, sounds, card films and streaming. On 30 December 2026 all 13 tests passed on a Waveshare ESP32-S3-Pico (2 MB PSRAM) with a 2" 240x320 touch LCD, its SD slot on the screen's wires, and a PCM5102A. That log is `VideoTestUI/TEST_RESULTS_v0.0.7.txt`. The one for v0.1.1 is `TEST_RESULTS.txt`.

- That was with the v0.0.7 player and films from the older encoder. Its `my_animations.cpp` has the v0.1.1 player, exactly as in `player/`, and `test_` functions at the end. After changing the player, replace that part of the file. Exporting over the file loses the `test_` functions.
- Card film (320x176): 14 pictures a second, none skipped, board 91% busy. Wi-Fi film (240x96, enlarged): 15 pictures a second, 9 skipped, board 74% busy. "Busy" is LVGL's core, and includes waiting for the wires the card and screen share.
- v0.1.1, for each picture of the 320x176 card film: unpack 30 ms, copy 10, draw 26, send 30. That is 14 pictures a second. v0.1.0 took 51, 11, 37 and 30. LVGL's core does the last three, and is now what holds films back.
- v0.1.1, 320x240 over Wi-Fi: 9 pictures a second, 13 skipped. v0.1.0: 7 and 62.
- Streamed with v0.0.8 at 320 pixels wide: 15 pictures a second, 7 skipped, 4.9 s ahead, 91% busy.
- A whole film of 1 hour 37 minutes was streamed over Wi-Fi without a problem (31 December 2026).
- Writing to the card fails now and then on this board. v0.0.8 gave up after one failed write. Anything that writes to a card must try again and read it back.
- PlatformIO does not notice when a file in `VideoTestUI/media` changes. Delete `media*.o` in `.pio`, or the old one stays in the firmware.
- The compiled `.bin` holds the Library's code. Never commit it.

## Not tested yet

- Other boards and screens.
- `SENT_MS` in `film.rs` was set before v0.1.1 ran on a board. From the figures above it can come down to about 0.2.
- The v0.0.6 player fixes: a full 320x480 film on a board with 2 MB of PSRAM, a card film while the computer goes to sleep, and pulling the card out while its films are being listed.
- Whether Finalize includes `my_animations.cpp`.
- ESP-IDF projects, Windows and macOS.
- The engine compiled for a web page.
- How the sound is through speakers. The real board sent it to the PCM5102A in time, but nobody has judged it by ear. Music again after a film is not tested either.
- Pulling a real SD card out during a film. The simulator uses a FAT disk in flash.
- Cards on boards that use SD_MMC. They are looked for at `/sdcard`.
- Music in LCD Wizard's own player on a board. VideoTestUI plays short MP3 and FLAC clips with ESP8266Audio 2.4.1, the same library.
- RTSP cameras. MJPEG was tested with a pretend camera.
- `MOVED_MS` in `film.rs` is still a guess, scaled from the simulator.
