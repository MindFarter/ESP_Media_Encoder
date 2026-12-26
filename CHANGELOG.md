# Changelog

## v0.0.6 (2026-12-26)

Fixes from a full review of v0.0.5.

- Fixed: `audio` and `film` on the command line could destroy the original, or an older file, when the names were the same or the run failed. A file is now replaced only when the new one is finished, and an original is never replaced. `encode` refuses to replace its original too.
- Fixed: a film that fills a 320x480 panel could play with sound but a black picture on boards with little memory. The player now leaves room for the picture first, and says so if it still does not fit.
- Fixed: closing the app forgot films from the watched folder that were still waiting. Films lost this way in older versions are not picked up again: add them by hand.
- Fixed: music files that do not say how long they are, such as `.aac`, were refused as damaged.
- Fixed: links to MP4 and M4A files with their index at the end failed on some websites.
- Fixed: buttons were slow, and the film could stop to load, when a film played from the card and the computer went to sleep.
- Fixed: songs from Ogg and Opus files lost their title, artist and album.
- Fixed: a device on the home network could keep boards out by sending its request very slowly.
- Fixed: the board could let go of the SD card while its list of films was still being read.
- Fixed: an empty cover picture beside a song stopped the song from being made.
- Fixed: copying to a card could replace a file ending in `.part` that was already there.
- `tests/library.py` makes its own test video, and checks most of these fixes.
- The README says clearly that this is a community project, with no link to LCD Wizard.
- Export `my_animations.cpp` again to get the fixed film player.

## v0.0.5 (2026-12-26)

- MP3 is now the default in the **Audio** tab, because it needs no extra decoder on the board. FLAC is still there, and the page says what it needs.
- New **Variable** MP3 quality: about the same sound as 320 in a smaller file. On the command line it is `--kbps 0`.

## v0.0.4 (2026-12-26)

New name, films from an SD card, and music.

- The app is now called **ESP32_Media_Encoder**. Before, it was ESP_Video_Encoder. Your Library, icons and boards' code are moved over by themselves.
- Films play from the board's SD card, without Wi-Fi or a computer. The list, buttons, skipping and carrying on where you stopped all work.
- The board player takes turns with the screen when the card is on the same wires, using LCD Wizard's own lock.
- New **Audio** tab. Makes lossless FLAC, MP3 and short interface sounds for LCD Wizard, from single songs or whole folders, with small covers.
- Lossless files are compared with the original, sample for sample, before they are kept.
- Copy films and music straight to an SD card. Files already there are never replaced. Cards the board cannot read are pointed out.
- Starting a film stops LCD Wizard's music, and the other way round.
- New command: `audio`.
- Fixed: the film player did not compile inside an LCD Wizard Arduino project. v0.0.3 was only compiled without Arduino.
- Fixed: the board could crash if a film had just been deleted or could not be opened.
- Fixed: after a film did not fit in memory, the board's film list stayed hidden.
- Export `my_animations.cpp` again. Boards with the v0.0.3 file will not find the renamed app.

## v0.0.3 (2026-12-26)

Films, streamed from your computer to an ESP32-S3 with sound.

- New **Films** tab with a Library. Add films by dropping them in, pasting a direct link, typing where they are, or watching a folder.
- New `.lvv` format for films. Only the parts of the picture that changed are sent.
- Play in the browser or on a board. Pause, skip, change the volume, and carry on where you left off.
- See what each board is playing and how much it has loaded ahead.
- RTSP and MJPEG cameras, picture only.
- New film player for the board, with its own film list and buttons. It finds the computer by itself, and keeps playing through short Wi-Fi breaks.
- `my_animations.cpp` can hold your icons and the film player together.
- Sound through an I2S chip. The pins are given back when the film ends, so LCD Wizard's music can use them.
- New commands: `film`, and `serve --boards-port`.
- `.lva` files, icon packs and icon-only exports work as before.
- Not tested on a real board yet. Playing `.lvv` files from an SD card is planned for v0.0.4.

## v0.0.2 (2026-12-26)

Smarter compression.

- New "smart" compression. The example catfish went from 152 KB to 107 KB at 200x200, and from 13.4 KB to 9.0 KB at 50x50. The pictures are exactly the same.
- The encoder tries both kinds of compression and keeps the smaller file.
- New **Compression** setting. **Easiest for the board** uses only the older kind, which takes less work to play. On the command line it is `--fastest`.
- The app now estimates how long the board needs for the busiest frame, and warns when that is too long.
- Full-screen animations need less memory: 91 KB instead of 111 KB for the 240x320 test.
- `.lva` files and icon packs from v0.0.1 still open and play. Export `my_animations.cpp` again to get the new player.
- Colours are now stored from dark to light.
- Added `CLAUDE.md`, with notes for reviewing the code in Claude Code.

## v0.0.1 (2026-12-26)

First version, for flat 2D animations.

- Local server with a dark web page, and a command line version.
- Opens MP4, MOV, WebM and other videos, GIFs, single drawings, spritesheets and numbered picture frames.
- Animated icons from 10x10 to 50x50, and full-screen animations up to 1024x1024.
- Background removal with soft edges, crop, trim, loop, play back and forth, or play once.
- Movement for a single drawing: spin, swing, bounce, float, pulse, shake and slide.
- Preview of the real result at real size, with warnings for file size, memory, flash and screen size.
- Icon packs that can be saved, shared and opened.
- One-file export for LCD Wizard (`my_animations.cpp`), and a header for other LVGL 9 projects.
- `.lva` format version 1 and a C player for LVGL 9.
- Example animation: a dancing catfish with a transparent background, at 200x200 and 50x50.
- GIFs and drawn frames keep their whole loop, up to 30 seconds.
