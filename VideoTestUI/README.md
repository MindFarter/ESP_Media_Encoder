# VideoTestUI

Test your board before you build anything. This is a ready-made LVGL 9 firmware that tries everything **ESP32_Media_Encoder** makes: animations, sounds, films from an SD card, and films over Wi-Fi. There is nothing to design.

**It works.** On a real board, all 13 tests passed with v0.0.7, and 12 of 13 with v0.1.1. The thirteenth, a film filling the whole screen over Wi-Fi, plays but skips a few more pictures than the test allows. See [the latest results](TEST_RESULTS.txt) and [the ones from v0.0.7](TEST_RESULTS_v0.0.7.txt).

![A film filling the screen of the real board](photos/full-screen-film.jpg)

[Watch the film play](photos/full-screen-film.mp4), or see [the passed tests on the board](photos/results.mp4) with v0.0.7.

## What you need

- Waveshare ESP32-S3-Pico (16 MB flash, 2 MB PSRAM)
- Waveshare 2" capacitive touch LCD, with an SD card slot
- PCM5102A sound chip
- An SD card, formatted as FAT32

This firmware is made for exactly these parts. For another screen or other pins, the board files need changing first.

| Part | Pin on the part | ESP32-S3 GPIO |
|---|---|---|
| Screen and SD card | SCK (SCLK) | 1 |
| | MOSI | 2 |
| | MISO | 42 |
| Screen | LCD_CS | 39 |
| | LCD_DC | 41 |
| | LCD_RST | 40 |
| | LCD_BL | 6 |
| SD card | SD_CS | 38 |
| Touch | TP_SDA | 15 |
| | TP_SCL | 7 |
| | TP_RST | 16 |
| | TP_INT | 17 |
| PCM5102A | BCK | 4 |
| | LCK (LRCLK) | 5 |
| | DIN | 8 |

| Screen and SD card | Pins | Sound chip |
|---|---|---|
| ![The back of the screen, with its wires](photos/screen-wiring.jpg) | ![The wires on the board](photos/board-pins.jpg) | ![The PCM5102A sound chip](photos/sound-chip.jpg) |

## Use it

1. Compile and flash this folder with either of these:
   - **[Vundu_Lab](https://vundu.dev/project/Vundu_lab):** open the folder in the **Compile** tab, choose **PlatformIO**, press **Compile**, then **Send to Flash**.
   - **PlatformIO:** open a terminal in this folder and run `pio run -t upload`.
2. Unplug the board's USB cable, wait a few seconds, and plug it in again. This gives the SD card a clean start.
3. Tap **Set up Wi-Fi** at the top of the screen. Type the password on your phone or on the board.
4. On your computer, open a terminal in the main folder, the one above this, and run `python3 start.py`. Leave it open.
5. Tap **Test everything**. It takes about two minutes, then shows the results.

Without Wi-Fi, everything except **Film over Wi-Fi** can still be tested.

A 30-second test film is copied to the SD card by itself. Nothing already on the card is changed.

The results are also printed in the serial monitor (115200 baud) every 10 seconds while the Results page is open. They never show your Wi-Fi name or password.

**If the card is not found**, tap **Card** at the top of the screen. It says what the card slot answered.

**The film goes on the card by itself, but it is quicker and gentler to copy it with your computer.** Make a folder called `films` on the card and copy `media/bunny.lvv` into it. The board then only has to read. When the board copies it, that takes a few minutes. It tries again if the card stumbles, and reads the whole film back to check it.

At start-up the board tries up to five ways for the card and the screen to share their wires, and keeps the first that lasts. The Monitor shows each try.

## Streaming

`python3 start.py` in the main folder opens the encoder, with a one-minute test film in its Library. Add your own films on its **Films** tab, then tap **Stream** on the board.

Compile the firmware on the same computer that streams: it picks up your Library's code by itself. The compiled `.bin` holds that code, so share this folder, not the `.bin`.

For the sharpest picture, turn the board on first. The **Films** tab then sets the panel to 320 x 240 by itself.

## The film player

Tap the picture to show the buttons. The corners at the bottom right switch to full screen, where the film covers the whole screen and its edges are cut off. Press again to see all of the picture. Tap or drag along the line to go anywhere in the film. The arrow at the top left goes back.

## What is tested

| Test | What it shows |
|---|---|
| Icons | 11 animated icons at once, 10 to 50 pixels |
| Large, full screen | 200 x 200 and 320 x 240, one with each kind of compression |
| Sounds | Button click, MP3 256, variable MP3, lossless FLAC |
| Film from SD card | 320 wide, 15 pictures a second, with sound |
| Music, then film | They take turns with the sound chip |
| Pause and skip | |
| Film over Wi-Fi | The first film in your Library that fits, 320 x 240 for the test film |

## Whose work is in here

- Code: MIT, MindFarter. `hardware.*`, `touch.*`, `lcd_pins.h`, `lw_math.h` and `partitions.csv` were written by LCD Wizard.
- *Big Buck Bunny* (both films, the music and the full-screen clip): (c) 2008 Blender Foundation, [peach.blender.org](https://peach.blender.org), [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/). Shortened and re-encoded.
- Icons: Microsoft Fluent Emoji, MIT, from LobeHub's packages. The catfish is MindFarter's.
