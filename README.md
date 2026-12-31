# ESP32_Media_Encoder    [![Ask DeepWiki](https://deepwiki.com/badge.svg)](https://deepwiki.com/MindFarter/ESP_Media_Encoder)

Three tools in one, for ESP32 screens:

- **Animations.** Turn short 2D animations into tiny files that play on the board itself. Make animated icons for buttons and panels, or fill the whole screen.
- **Films.** Play whole films with sound on an ESP32-S3, from its SD card or streamed from your computer over your home Wi-Fi. Cameras too.
- **Audio.** Turn any music into files that play well on a board: MP3, lossless FLAC, or short interface sounds.

It works alongside [LCD Wizard](https://lcdwizard.com) and with any LVGL 9 project.

> [!IMPORTANT]
> **ESP32_Media_Encoder is not affiliated with LCD Wizard in any way.** It is not made, endorsed or supported by LCD Wizard.
>
> It was created by a community member to help the community with media on ESP32 boards, and to help the wider LVGL community.
>
> This app will always remain open source, and it is maintained by the community.
>
> Please report problems with this app here, not to LCD Wizard.

![A dancing catfish at 200x200 with a transparent background](docs/catfish.gif)

![The encoder with the catfish loaded](docs/screenshot.png)

![The film Library, with a board playing](docs/films.png)

The film in the picture is Big Buck Bunny, (c) Blender Foundation, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).

![The Audio page, with an album ready for an SD card](docs/audio.png)

**Version 0.1.1. It works on a real ESP32-S3.** Animations, sounds, films from an SD card and films over Wi-Fi all play on a real board. See [Tested on a real board](#tested-on-a-real-board), and [test your own board](VideoTestUI/README.md) before you build anything.

## Contents

- [Tested on a real board](#tested-on-a-real-board)
- [How small is it?](#how-small-is-it)
- [Install](#install)
- [How to use it](#how-to-use-it)
- [Put it in LCD Wizard](#put-it-in-lcd-wizard)
- [Compile, flash and monitor with Vundu_Lab](#compile-flash-and-monitor-with-vundu_lab)
- [Films](#films)
- [Audio](#audio)
- [Icon packs](#icon-packs)
- [Use it in other LVGL 9 projects](#use-it-in-other-lvgl-9-projects)
- [Command line](#command-line)
- [Warnings](#warnings)
- [How it works](#how-it-works)
- [Floorplan](#floorplan)
- [Problems and fixes](#problems-and-fixes)
- [For developers](#for-developers)

## Tested on a real board

This is a working project. Version 0.1.1 was tested on this hardware on 31 December 2026:

| Part | Used in the test |
| --- | --- |
| Board | Waveshare ESP32-S3-Pico, 16 MB flash, 2 MB PSRAM |
| Screen | Waveshare 2" capacitive touch LCD, 240x320, used on its side |
| SD card | 32 GB, in the screen's own slot, sharing its wires with the screen |
| Sound | PCM5102A I2S DAC |

![A film filling the whole screen of the real board](VideoTestUI/photos/full-screen-film.jpg)

**[Watch a film play on the board](VideoTestUI/photos/full-screen-film.mp4)** (12 seconds, no sound). The film was streamed over Wi-Fi and fills the screen. The camera makes it look paler and less sharp than it is.

| Test | Result | What the board measured |
| --- | --- | --- |
| Board | ✅ Pass | 76 KB of internal memory and 1859 KB of PSRAM free |
| SD card | ✅ Pass | A film copied and checked. Reads 1516 KB a second, writes 1260; films need about 130 |
| Icons | ✅ Pass | 11 animated icons at once, screen drawn 54 times a second, board 47% busy |
| Large animation, 200x200 | ✅ Pass | Each picture unpacks in 10 ms, 42 ms at worst. It has 83 ms |
| Full-screen animation, 320x240 | ✅ Pass | Each picture unpacks in 11 ms, 36 ms at worst. It has 125 ms |
| Button click | ✅ Pass | 22050 Hz |
| MP3, 256 kbps | ✅ Pass | 48000 Hz, 1 gap in 5.9 seconds |
| MP3, variable | ✅ Pass | 48000 Hz, 2 gaps in 5.9 seconds |
| FLAC, lossless | ✅ Pass | 48000 Hz, 1 gap in 5.9 seconds |
| Film from the SD card, 320x176 | ✅ Pass | 14 pictures a second with sound, 0 skipped, board 94% busy |
| Music, then a film | ✅ Pass | The music stopped and the film took over the sound chip |
| Pause and skip | ✅ Pass | Paused, skipped 15 seconds, carried on playing |
| Film over Wi-Fi, 320x240 | ⚠️ Check | It plays with sound, 4.9 seconds loaded ahead, but at 9 pictures a second with 13 skipped. The test allows 9 skipped |

A film that fills all 320x240 pixels is the most this board can be asked for. A wide film is easier, because it has fewer pixels: with v0.0.8, one of 320x128 ran at 15 pictures a second.

All 13 tests passed with v0.0.7, when the film over Wi-Fi was a smaller one: [watch those results on the board](VideoTestUI/photos/results.mp4), or read [that log](VideoTestUI/TEST_RESULTS_v0.0.7.txt).

![The board with its screen, SD card and sound chip](VideoTestUI/photos/everything-connected.jpg)

### A full film over Wi-Fi

**A whole film of 1 hour 37 minutes was streamed to the same board over Wi-Fi, from start to finish, without a problem.**

Before that, a 28-minute film was streamed with an older version, with the board running from a battery pack. The sound was crisp and clear, and stayed perfectly in sync with the picture for the full 28 minutes. Very dark scenes looked slightly blocky. Newer versions improve this: [encode the film again](#dark-and-smooth-scenes) to see it.

### Power

Measured at the board's USB-C plug with a Hidance HDC-085C USB-C multimeter. This is the whole setup: board, screen, SD card and DAC. These are the highest readings seen.

| Playing | Volts | Amps | Watts |
| --- | --- | --- | --- |
| Film from the SD card | 5.06 V | 0.25 A | 1.26 W |
| Film over Wi-Fi | 5.06 V | 0.25 A | 1.26 W |

The Wi-Fi reading stayed steady over the full 28 minutes, and was the same from a battery pack. A USB meter does not show very short peaks, so allow some room: a 5 V supply of 500 mA or more. The DAC was plugged into the back of a HiFi amplifier during these tests. That takes no extra power from the board, because the HiFi has its own.

### The evidence

**The log:** [the full monitor output from the board](VideoTestUI/TEST_RESULTS.txt).

**Try it on yours:** [VideoTestUI](VideoTestUI/README.md) is the firmware that ran these tests. It is ready to compile, with nothing to design.

What this does not show yet:

- Cameras, and other boards and screens, have not been tested. Please report how it runs on yours.

## How small is it?

The dancing catfish is the example animation. It has detailed shading, 16 drawings, and a transparent background with smooth edges.

| Catfish, 32 colours | Plain spritesheet | GIF of the same frames | .lva |
| --- | --- | --- | --- |
| 200x200 | 1.8 MB | 152 KB | 107 KB |
| 50x50 | 117 KB | 14.6 KB | 9.0 KB |

Flat artwork gets much smaller:

| Flat test drawings | Plain spritesheet | .lva |
| --- | --- | --- |
| Wheelbarrow icon, 50x50, 24 frames, 16 colours | 176 KB | 1.3 KB |
| Digging icon, 50x50, 24 frames, 16 colours | 176 KB | 1.9 KB |
| Full screen, 240x320, 10 seconds, 64 colours | 21 MB | 66 KB |

"Plain spritesheet" means every pixel of every different frame stored in full: 2 bytes a pixel, or 3 with a transparent background.

Your sizes depend on the artwork. Flat colours and a still background give the smallest files. Shading and texture make them bigger.

Try the example yourself: drop [`examples/catfish.gif`](examples/catfish.gif) into the encoder. The finished `.lva` files are beside it.

## Install

Download the project, open a terminal in its folder, and run:

```
python3 start.py
```

Your browser opens at `http://localhost:8565`. Leave the terminal open while you use it. Press `Ctrl+C` in it to stop.

**On Linux (64-bit)** it is ready to run, with nothing to build. **On Windows or a Mac**, install Rust 1.89 or newer from [rustup.rs](https://rustup.rs) first. It then builds itself the first time, which takes a few minutes.

You also need FFmpeg for videos, films, cameras and music. GIFs and pictures work without it. On Ubuntu:

```
sudo apt install ffmpeg
```

To build it yourself on any computer, run `cargo run --release` instead.

A one-minute test film is put in your Library the first time. Delete it if you do not want it: it does not come back.

If you used this when it was called ESP_Video_Encoder, your films, icons and boards' code are moved over the first time you start it.

Everything runs on your own computer. Nothing is uploaded. Until you add a film or a camera, nothing else on your network can reach it either. See [who can reach the Library](#who-can-reach-the-library).

## How to use it

### 1. Get an animation

You can use any of these:

- **An AI clip.** Ask for flat 2D cartoon style and a *plain bright green background*. Ask for the character to move *on the spot* if you are making an icon. For example: "Flat 2D cartoon worker digging with a shovel, side view, plain bright green background, looping."
- **Your own drawings.** Draw the frames in Krita, Aseprite, Inkscape or on paper, and save them as `dig_1.png`, `dig_2.png` and so on. Drop them all in together. PNGs with a see-through background work best.
- **One drawing.** Drop in a single picture and choose a movement, such as Swing for a bell or Spin for a gear.
- **A GIF.**
- **A spritesheet.** Drop it in, tick **It is a spritesheet**, and give its columns and rows.

### 2. Choose what you are making

- **Icon** is 10x10 to 50x50 pixels. Simple shapes read well at 10x10. People need at least 20x20, and look best from 32x32.
- **Full screen** uses the size of the board you pick.

Pick your **Board** so the warnings are right for it. If yours is not listed, choose **Other board** and fill in **Board details**.

### 3. Adjust it

| Setting | What it does |
| --- | --- |
| Start at, Length | Uses only part of a longer clip |
| Frames a second | 12 suits icons and 15 suits full screen. Lower is smaller |
| Then | Loop, play back and forth, or stop at the end |
| Colours | 16 suits most icons. Use more if colours look wrong |
| Background | Removes the background colour, or keeps it |
| Strength | Raise it if a coloured edge is left. Lower it if parts of the drawing vanish |
| Only around the outside | Keeps white eyes when the background is white too |
| Zoom in on the drawing | Fills the icon with the character instead of empty space |
| Pixel art | Keeps hard pixel edges |
| Video clean-up | Steadies flicker from video. Set it to 0 for drawings |
| Compression | **Smallest file** suits nearly everything. **Easiest for the board** makes a larger file that takes less work to play |
| Crop | Drag a box on the picture to use only that part |

The preview is the real finished file, played at real speed. Click the colour dots to see it on different backgrounds.

### 4. Save it

Give it a name and press **Add to pack**. Or save just that one as an `.lva`, a GIF or a spritesheet.

## Put it in LCD Wizard

You do this once for each project. You never edit the code LCD Wizard writes.

1. In LCD Wizard, place a **Button**, **Panel** or **Container** where the animation should go. In the Inspector, give it a name, such as `Worker`.
2. Open **File > Project settings > Your own code** and tick **My own code: setup and loop hooks**.
3. Export your project from LCD Wizard as normal, for Arduino with LVGL 9.
4. In the encoder, type `Worker` in the **LCD Wizard widget** box beside the animation. To show it in several places, type the names with commas: `Worker, Worker2`.
5. Press **Export for LCD Wizard**. This saves `my_animations.cpp`.
6. Put `my_animations.cpp` in the project folder, beside the `.ino` file.
7. Build and flash as you normally do, or [with Vundu_Lab](#compile-flash-and-monitor-with-vundu_lab).

The animation appears in the middle of the widget. Touches pass through it, so a button still works as a button. It rests while its screen is hidden.

**When you export from LCD Wizard again**, unzip it over the same folder. Your `my_animations.cpp` stays.

**When you change an animation**, export `my_animations.cpp` again and replace the old one.

**If your project already has its own `user_loop()`**, open **Export options** and tick **My project already has its own user_loop()**. Then add this line inside yours:

```cpp
extern void lva_animations(void); lva_animations();
```

**On ESP-IDF**, rename the file to `my_animations.c` and put it in `main/src/`. Then run `idf.py reconfigure` once.

**If you changed the code prefix** in LCD Wizard, type the same prefix in **Export options**.

LCD Wizard's MicroPython and ESPHome exports do not support your own code, so this does not work with them.

You can also save a **Spritesheet** and add it to LCD Wizard's Assets tab for its Sprite widget. That needs no code, but it needs the Pro plan and uses far more memory. The columns and rows are in the file name.

## Compile, flash and monitor with Vundu_Lab

[**Vundu_Lab**](https://vundu.dev/project/Vundu_lab) takes your project from a folder to a running board, all in one window. It is free and open source, and made by the same author as this encoder. It works with LCD Wizard exports, PlatformIO projects and Arduino sketches.

1. Open your project's folder in the **Compile** tab. For [VideoTestUI](VideoTestUI/README.md), choose **PlatformIO**.
2. Press **Compile**, then **Send to Flash**, and flash your board.
3. Open the **Monitor** tab to see what the board says. The test results in this README come from the board's serial monitor.

Get it from [vundu.dev/project/Vundu_lab](https://vundu.dev/project/Vundu_lab).

## Films

A film can play from the board's SD card, or stay on your computer and be streamed over Wi-Fi. The same player does both.

### What you need

- An ESP32-S3 with PSRAM, 2 MB or more, and PSRAM switched on in the board settings.
- An SD card for films without Wi-Fi, or the board and the computer on the same home network.
- For sound, an I2S sound chip such as a PCM5102A. Without one, films play silently.

### 1. Add a film

Open the **Films** tab. Check your panel's width and height first. When a board is on and has found this computer, its size is filled in for you. Then add a film in any of these ways:

- **Choose a film**, or drop one on the page. MP4, MKV, WebM, MOV, AVI and `.vav` all work.
- Paste **a link that goes straight to a video file**. Press **Look at it** to see its length and size before anything is fetched. Links to pages that show a video do not work.
- Type **where the film is on this computer**. It is not copied, so this suits big files.
- **Watch a folder.** New films in it are added by themselves.

Each film is made once to fit your panel, then it is ready for any number of boards. Press **Play here** to watch the finished film in the browser.

| Setting | What it does |
| --- | --- |
| A wide film on a tall screen | Lays the film along the screen, so you turn the board on its side |
| Fill the panel | Cuts off the edges instead of leaving black bars |
| Quality | **Smaller**, **Balanced** or **Best**. Smaller also gives the board less work |
| Frames a second | 15 suits most boards |

A two-hour film takes roughly 700 MB to 1.5 GB on your computer, depending on the panel and on how much moves.

### 2. Put the player in LCD Wizard

You do this once for each project.

1. In LCD Wizard, place a **Panel** where films should play, and name it, such as `FilmPanel`. A full-screen panel looks best.
2. For streaming, add LCD Wizard's own **WiFi Setup** widget. For films on a card, add the SD card under **Hardware > Devices**. You can have both.
3. Open **File > Project settings > Your own code** and tick **My own code: setup and loop hooks**.
4. Export the project from LCD Wizard for Arduino with LVGL 9.
5. In the encoder's **Films** tab, type `FilmPanel` in **LCD Wizard panel to play films in**.
6. Type your sound chip's **BCLK**, **LRCLK** and **DIN** pins. They can be the same pins LCD Wizard's music player uses. Leave all three empty for no sound.
7. Press **Export for LCD Wizard**, and put `my_animations.cpp` beside the `.ino`.
8. Build and flash as you normally do, or [with Vundu_Lab](#compile-flash-and-monitor-with-vundu_lab).

The same file holds your icon pack too. You do not need to export again when you add films.

### 3. Play

Your films are listed on the panel. Tap one to play it.

![The player on a 320x240 screen: the buttons, a film as it is, and the same film full screen](docs/player.png)

Tap the picture to show the buttons. They hide by themselves after 4 seconds.

| Button | What it does |
| --- | --- |
| Arrow, top left | Back to your films |
| Big button in the middle | Pause and play |
| **-10** and **+10** | Skip 10 seconds |
| The line | Tap it or drag along it to go anywhere in the film |
| **-** and **+** | Volume |
| Corners, bottom right | Full screen. The film fills the panel and its edges are cut off. Press again to see the whole picture |

A small film is always made as big as the panel allows, so films you made for another size do not sit in a small box. For the sharpest picture, make sure **Panel width** and **Panel height** match your screen the way you hold it, such as 320 x 240, before you add the film.

You can also play from the computer. Boards appear under **Boards playing now**, where you can see the place in the film and how much is loaded ahead. Each film has a button to send it to a board. A film you stop carries on from the same place next time, on the board or in the browser.

LCD Wizard's music and your films share the sound chip. Starting a film stops the music, and starting music stops the film.

### Films from an SD card

1. Format the card as **FAT32**. ESP32 boards cannot read exFAT, which is what most cards over 32 GB come with.
2. Put the card in your computer. In the **Films** tab, choose it under **SD card**.
3. Press **SD card** beside a film, or **Copy all films to the card**.
4. Eject the card and put it in the board.

The films go in a folder called `films`. The board lists them with `SD:` in front of the name, and plays them without Wi-Fi or the computer. Skipping works, and each film carries on where you stopped, which the board notes in `films/places.txt`.

If your computer does not show the card, choose **Another folder** and type where it is. Or press **SD card** with no card in, and the file is saved for you to move yourself.

A film on a card can be up to 1.8 GB. That is over two hours for most films on a small panel.

### Dark and smooth scenes

Squares show most in the dark and on smooth things: clouds, sky and sand. The encoder takes extra care there. In real desert scenes with blowing sand, neighbouring blocks match about two and a half times as well in v0.0.8 as in v0.0.7. Colours and fine detail are better too.

- Films made with older versions need to be added again to look better. The board does not need new firmware for this.
- Films are usually bigger than before, with a third more picture data in most scenes, and about double in sand and sky. Choose **Smaller** if space matters.

Thank you to the forum member who suggested where to look.

### .vav films

Films made with [Vundu_AAV](https://github.com/MindFarter/Vundu_AAV) can be added like any other film. A `.vav` is a much smaller file than most MP4s, so it takes less room on your computer. The board plays the same kind of film whichever you start from, so the board's work does not change.

Links to `.vav` files are not supported yet: download the film first.

### Cameras

Open **Add a camera** and give its RTSP or MJPEG address. It appears in the Library and on the boards like a film, but live and without sound. The camera's password stays on your computer.

### Who can reach the Library

When you add your first film or camera, the encoder opens port 8566 to your home network. Boards can get the film list, the films, and orders such as pause. They cannot reach the page, add or delete anything, or see your other files.

Every board needs the code that is written into your `my_animations.cpp`, so do not share that file once it has the film player in it. Films are not encrypted on the way. Use this on a home network, not on public Wi-Fi.

### Your own buttons

If you write your own code, paste this into it and call what you need. The film ids are in the Library's file names.

```cpp
extern "C" {
void lvv_player_play(const char *id, uint32_t ms);
void lvv_player_pause(bool pause);
void lvv_player_skip(int seconds);
void lvv_player_volume(int percent);
void lvv_player_stop(void);
void lvv_player_full(bool full);
}
```

## Audio

LCD Wizard already plays music from an SD card. The **Audio** tab makes files that suit it, whatever you start with: WAV, FLAC, AIFF, ALAC, M4A, OGG, Opus, MP3 and more.

| Kind | What you get | Good for |
| --- | --- | --- |
| **MP3** (the default) | 128 to 320 kbps, or variable | Most boards. It needs no extra decoder, and titles, covers and skipping all work |
| **Lossless (FLAC)** | CD-quality music stays exactly the same, sample for sample, in a smaller file than WAV | Boards with PSRAM and room for an extra decoder |
| **Interface sound** | A short WAV or MP3 under LCD Wizard's 256 KB limit | Clicks, alarms and alerts |

Good to know:

- Boards play 16-bit stereo. Finer music, such as 24-bit 96 kHz, is brought down to that with care. The page tells you when it does this.
- **Variable** MP3 uses more data for busy parts and less for quiet ones. It sounds about the same as 320 and is usually smaller. LCD Wizard skips by how far through the file it is, so a skip can land a little off.
- FLAC adds a decoder to the board, which takes flash and memory. It always plays from the start, and its titles and covers are not shown.
- MP3s keep their sound untouched, unless you ask for a smaller MP3.
- Making a FLAC from music that was already compressed cannot bring back what was lost. The page tells you.
- Covers are made small enough for the board. A `cover.jpg` or `folder.jpg` beside the music is used when a song has none.

### Put music on the board

1. In the **Audio** tab, choose the kind, then add songs or a whole folder.
2. Put a FAT32 card in your computer, choose it, and press **Copy all music to the card**. It is sorted into `music/Artist/Album`.
3. In LCD Wizard, add the SD card under **Hardware > Devices**.
4. Add an **Internet Radio** widget, or use the one you have. In its settings, set **Also plays the MP3 files in** to `/music`.
5. Only if you made FLAC files, set **File types** to **MP3, WAV, AAC and FLAC**.
6. To skip inside MP3s, turn on **Shuffle, repeat all and seek**.

LCD Wizard's list holds 256 songs.

### Use an interface sound

1. Set **Kind** to **Interface sound**, add the sound and press **Save**.
2. In LCD Wizard, open **Assets**, press **Add sound** and choose the file.
3. Give a button the action **Play audio**, and choose **A sound of the design**.
4. When you flash the board, upload the filesystem as well, or the sound is silent.

## Icon packs

The pack on the right is saved after every change, so it is still there next time.

To share it, fill in **Pack name**, **Made by** and **Licence**, then press **Save pack**. This makes one zip file with every animation and a moving preview of each. The widget names you typed are saved in it too.

To use someone's pack, press **Open a pack**. Its icons are added to yours. Type a widget name beside the ones you want. The rest are left out of the export and take no space on the board.

Only share artwork you made or have permission to share.

## Use it in other LVGL 9 projects

1. Add animations to the pack.
2. Open **Export options** and press **Export for other LVGL projects**. This saves `animations.h`.
3. Copy the files from the [`player`](player) folder into your project, with `animations.h` beside them.
4. Show an animation:

```c
#include "animations.h"

lv_obj_t *anim = lv_lva_create(lv_screen_active(), lva_worker, sizeof(lva_worker));
lv_obj_align(anim, LV_ALIGN_TOP_LEFT, 20, 20);

lv_lva_pause(anim, true);   /* hold it */
lv_lva_pause(anim, false);  /* carry on */
lv_lva_restart(anim);       /* from the start */
```

The player has no other libraries to install. Call it from the same task as LVGL.

## Command line

After building, the program is `target/release/esp32-media-encoder`.

```
esp32-media-encoder encode dig.mp4 -o dig.lva --size 50x50 --fps 12 --colours 16
esp32-media-encoder encode bell.png -o bell.lva --size 32x32 --motion swing
esp32-media-encoder encode frames/*.png -o walk.lva
esp32-media-encoder encode scene.mp4 -o scene.lva --size 240x320 --fps 15 --seconds 10 --colours 64 --keep-background --fill
esp32-media-encoder encode big.gif -o big.lva --size 200x200 --colours 32 --fastest
esp32-media-encoder inspect dig.lva
esp32-media-encoder export Worker=dig.lva Alarm=bell.lva -o my_animations.cpp
esp32-media-encoder film holiday.mp4 -o holiday.lvv --size 240x320 --fps 15 --quality balanced
esp32-media-encoder audio song.wav -o song.flac
esp32-media-encoder audio song.flac -o song.mp3 --kbps 256
esp32-media-encoder audio song.flac -o song.mp3 --kbps 0
esp32-media-encoder audio click.wav -o click_small.wav
esp32-media-encoder serve --port 9000 --boards-port 9001 --no-open
```

Add `--help` after any command to see everything it can do.

## Warnings

Warnings tell you what to change. They never stop you from saving.

| Check | Amber | Red |
| --- | --- | --- |
| Icon file | Over 4 KB | Over 10 KB |
| Clip file | Over 200 KB | Over 500 KB |
| Share of the board's flash | Over 5% | Over 20% |
| Memory, board without PSRAM | Over 50 KB | Over 110 KB |
| Memory, board with PSRAM | Over a quarter of it | Over three quarters of it |

There are also warnings when the animation is bigger than the screen, too long, too small to read, or loses colours. The app also estimates how long an ESP32-S3 needs to unpack the busiest frame. It warns you when that is close to the time each frame is shown. The estimate comes from a simulated board, so treat it as a guide.

Films get a warning when busy scenes would take the board longer than each frame lasts.

These limits are starting points and will change after tests on real boards.

## How it works

1. **One colour list.** Each pixel is a small number that points to a colour. Each colour has its own transparency, so edges are smooth.
2. **Small tiles.** A tile that did not change, or only moved, costs almost nothing.
3. **Smart guessing.** Each remaining pixel is guessed from its neighbours and the previous frame. Only the surprises take up space, and the guesses improve as the animation plays.
4. **Only changes are redrawn.** The board sends LVGL just the parts that changed.

There is an older kind of compression too, based on DEFLATE. It takes about a third of the work to play, and sometimes makes the smaller file for tiny flat icons. The encoder tries both and keeps the smaller one.

Each file is decoded again and compared before it is saved. The board also checks a file before playing it.

Films work differently. A film is cut into 16x16 blocks, and each frame sends only the blocks that changed or could not be moved from somewhere else in the last picture. Those are packed together as one small JPEG. In five test films this took 8 to 33% less space than sending every frame as a JPEG, and the board unpacked only about half of the picture each time. The board loads several seconds ahead, plays the sound on time, and shows each picture when the sound reaches it. The details are in [docs/STREAMING.md](docs/STREAMING.md).

The `.lva` file format is written up in [docs/FORMAT.md](docs/FORMAT.md). It was inspired by [RV565](https://github.com/elixpo/rv565), but the two formats are different and no RV565 code is used.

## Floorplan

[![Floorplan of the project](docs/floorplan.png)](docs/floorplan.html)

| Part | Folder | What it does |
| --- | --- | --- |
| The screen people use | `app/web` | The page where you add, adjust, preview and export |
| Local app | `app/src` | Opens files, keeps the pack and the Library, encodes music, copies to SD cards, serves the page, and streams to boards |
| Animation engine | `engine` | Does the picture work and makes `.lva` files. The smart compression is in `engine/src/smart.rs` |
| Board player | `player` | Plays `.lva` files and streamed films on the board, in LVGL 9 |
| Start | `start.py`, `server` | Starts the encoder. `server` has it ready built for Linux, and the test film |
| Test firmware | `VideoTestUI` | A ready-made firmware that tries everything on a real board |
| Tests | `engine/tests`, `tests` | Check that the board shows exactly what the preview showed |

For the full map you can click through, download [docs/floorplan.html](docs/floorplan.html) and open it in a browser. It was made with the Floorplan plugin for Claude Code.

## Problems and fixes

| Problem | Fix |
| --- | --- |
| "Videos need FFmpeg" | Run `sudo apt install ffmpeg`, then try again |
| "Port 8565 is busy" | The encoder may already be open at `http://localhost:8565`. Or stop the other one with `Ctrl+C` |
| Parts of the drawing vanish | Lower **Strength**, or tick **Only around the outside** |
| A green edge is left | Raise **Strength** |
| Colours look wrong | Choose more **Colours** |
| Error: `ui_Worker` was not declared | The widget name does not match. Check it in LCD Wizard's Inspector, then export again |
| Error: multiple definition of `user_loop` | Tick **My project already has its own user_loop()** in **Export options** |
| It builds, but nothing shows | Check that **My own code: setup and loop hooks** is ticked in LCD Wizard, then export the project again |
| It plays slowly or jerks | Choose **Compression: Easiest for the board**, or fewer **Frames a second** |
| The board says "Looking for ESP32_Media_Encoder" | Check that both are on the same network and the encoder is running. On Ubuntu, let boards through the firewall: `sudo ufw allow 8566`. If it still fails, type this computer's address under **If the board cannot find this computer** and export again |
| The board says "This board is not known" | Its file came from another computer or an older Library. Export `my_animations.cpp` again |
| "No films for this size of panel yet" | The films were made for a bigger panel. Add them again with this panel's size |
| A film stutters | Choose **Smaller** quality, fewer **Frames a second**, or a smaller panel. Full screen sends more to the screen, so try without it too |
| Dark scenes look blocky | Add the film again with v0.0.8 or newer, or choose **Best** quality |
| There are black bars | The film is wider or taller than the screen. Press the full-screen button. If bars are on all four sides, export `my_animations.cpp` again |
| A film stops to load | The Wi-Fi is too slow where the board is. Move it closer, or choose **Smaller** quality |
| No sound | Check the three pins, then export again |
| The card's films are not listed | Check that the card is FAT32 and the films are in a folder called `films`. Films made for a bigger panel are left out |
| "That film on the SD card is damaged" | Copy it again, and eject the card before you take it out |
| A FLAC does not play | Set **File types** to **MP3, WAV, AAC and FLAC** in the radio widget. The board needs PSRAM |
| A large animation does not show | The board ran out of memory. Use a smaller size |

## For developers

```
cargo test
```

This needs a C compiler (`gcc`). It checks the encoder, then compiles the board player with memory checking on. It compares every frame, and feeds the player thousands of damaged files.

To test the exported file in real LVGL, download LVGL 9, run `cargo build --release`, make three animations and run:

```
tests/lvgl/run.sh /path/to/lvgl worker_50x50.lva bell.lva scene_240x320.lva
```

Use full paths for the three files.

To test the Library, music, card copying, and what a home network can reach:

```
tests/library.py
```

It needs FFmpeg and `cargo build --release`, and makes its own test video. You can give it one of yours instead, with sound and 30 seconds or longer.

`tests/board/run.sh` builds the film player as real ESP32-S3 firmware and plays films on a simulated board, from a card and over the network, with the card pulled out, dropped connections, a slow network and damaged data. The notes at the top of the file say what it needs.

 [CLAUDE.md](CLAUDE.md) has the rules to keep when changing the code.

The `engine` folder uses no files or network, so it is meant to be compiled for a web page too. That has not been tested yet.

**Planned for later:** larger screens, subtitles, and sound from cameras.

## Licence

MIT, (c) 2026 [MindFarter](https://github.com/MindFarter). See [LICENSE](LICENSE).
