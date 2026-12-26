# Films: the `.lvv` format, the network and the SD card

`.lvv` is for films and cameras. `.lva`, for short animations, is in [FORMAT.md](FORMAT.md).

All numbers are little-endian.

## A stream

A header, then records one after the other. A finished file ends with an index for skipping. The server uses it and never sends it. A board reads it when it plays from a card.

### Header

| Offset | Size | What |
| --- | --- | --- |
| 0 | 4 | `LVV1` |
| 4 | 1 | Version, 1 |
| 5 | 1 | Bit 0: has sound. Bit 1: live camera |
| 6 | 2 | Size of the whole header |
| 8, 10 | 2, 2 | Width and height. Both divide by 16 |
| 12 | 4 | Time for each frame, in microseconds |
| 16 | 4 | Number of frames, 0 when live |
| 20 | 4 | Length in milliseconds, 0 when live |
| 24 | 2 | Sound samples a second, or 0 |
| 26 | 1 | Sound channels: 2, or 0 |
| 27 | 1 | 0 |
| 28 | 8 | Where the index starts in the file |
| 36 | 4 | CRC-32 of the header, counted with these four bytes as 0 |
| 40 | 128 | Two JPEG quantisation tables, brightness then colour, in JPEG's zigzag order |
| 168 | | Four JPEG Huffman tables: brightness DC and AC, colour DC and AC. Each is 16 counts, then the values |

### Records

8 bytes, then the data: one letter for the kind, 3 bytes for the size of the data, and 4 bytes for the time in milliseconds.

| Kind | What |
| --- | --- |
| `K` | A full picture. There is one at least every 5 seconds, 10 for a camera, and at each change of scene |
| `P` | What changed since the last picture |
| `A` | Sound |
| `E` | The end |

Sound is sent up to 400 ms before the picture it goes with. A `K` comes before the sound for its own moment, so a stream can start at any `K`.

### Pictures

The picture is cut into 16x16 blocks, left to right and top to bottom.

A `P` record starts with 2 bits for each block, lowest bits first: 0 keep it, 1 move it from the last picture, 2 it is sent. Then two signed bytes for each moved block, x and y, up to 15 pixels each way. Moves read the picture as it was before this record. A `K` record leaves both parts out, because every block is sent.

The sent blocks follow as the scan of one JPEG: baseline, 4:2:0, 16 pixels high and 16 wide for each block. Add the tables from the header and any JPEG reader can open it. That is how the browser plays it.

A board turns each block straight into RGB565 with the exact sums in `engine/src/jpeg.rs`, including a 4x4 pattern that hides the colour steps. The encoder does the same sums, so it always knows what the board is showing.

### Sound

32,000 samples a second, in stereo. Each record has 1,024 samples as IMA ADPCM: 8 bytes with the starting value and step for each side, then one byte for each pair, left in the low 4 bits.

### Index

`IDX1`, a 4-byte count, then the time (4 bytes) and place in the file (8 bytes) of each `K`.

## The network

Port 8566, or the one given to `--boards-port`.

**Finding the computer.** A board sends the UDP text `ESP32_Media_Encoder?` to the whole network. The encoder answers `ESP32_Media_Encoder!`.

**Everything else is plain HTTP/1.0**, `GET` only. Each request needs `code=`, which the exported file holds.

| Request | Answer |
| --- | --- |
| `/films?w=240&h=320` | One film a line, separated by tabs: id, length, place to carry on from, name. Only films that fit |
| `/stream/<id>?ms=60000` | The stream, from the last full picture before that time |
| `/board?id=&film=&state=&ms=&ahead=&late=&volume=` | A board sends this every second. The answer is empty or one order: `play <id> <ms>`, `seek <ms>`, `pause`, `resume`, `stop` or `volume <0-100>` |

If a connection breaks, the board asks again from just before the last record it has, and skips what it already received.

## The SD card

The board looks in `films` on the card, at `/sd/films` or `/sdcard/films`, for files ending in `.lvv`. It reads the first 40 bytes of each to learn its size and length, and lists the ones that fit the panel.

To skip, it searches the index for the last full picture before the time asked for. Places in a file have to stay under 0x70000000 bytes, about 1.8 GB.

`films/places.txt` holds where each film was left: an id made from the file name, a space, and milliseconds. The board writes it when a film is paused, stopped or finished.
