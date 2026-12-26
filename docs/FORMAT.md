# The .lva file

An `.lva` file holds one looping animation for a small screen. Every number is little-endian. The Rust code is in `engine/src/codec.rs` and `engine/src/smart.rs`. The C code is in `player/lva_decoder.c`.

There are two kinds of compression. Method 1 is DEFLATE and method 2 is smart. The player opens both.

## Header, 32 bytes

| Offset | Size | What it is |
| --- | --- | --- |
| 0 | 4 | `LVA1` |
| 4 | 1 | Compression method, 1 or 2 |
| 5 | 1 | Header size, 32 |
| 6 | 2 | Width, 1 to 1024 |
| 8 | 2 | Height, 1 to 1024 |
| 10 | 2 | Number of frames |
| 12 | 2 | Milliseconds per frame |
| 14 | 2 | Number of colours, 1 to 256 |
| 16 | 1 | Tile size in pixels: 4 or 8 for method 1, 8 or 16 for method 2 |
| 17 | 1 | Method 1: compression window, 9 to 15, meaning 2 to that power in bytes. Method 2: 0 |
| 18 | 1 | Method 1: bits per stored pixel, 4 or 8. 4 needs 16 colours or fewer. Method 2: 0 |
| 19 | 1 | Bit 0: loop. Other bits are 0 |
| 20 | 4 | Size of the whole file |
| 24 | 4 | 0, kept for later |
| 28 | 4 | CRC32 of the whole file, leaving out these four bytes |

## Colours

Next come the colours, 4 bytes each: blue, green, red, alpha. This is the order LVGL uses. When an animation has see-through parts, colour 0 is fully clear. The rest run from dark to light, which helps method 2.

## Method 1 frames: DEFLATE

Each frame is a length followed by that many bytes of raw DEFLATE data.

- The length uses 7 bits per byte, lowest first. The top bit is set when another byte follows. It has at most 4 bytes.
- A length of 0 means nothing changed.
- The DEFLATE window carries on from one frame to the next, so a frame can reuse data from earlier ones.
- Each frame ends on a sync flush. Its last four bytes, `00 00 FF FF`, are always the same, so they are left out.

The picture starts as all colour 0, with its size rounded up to whole tiles. Frame 0 is drawn on that. To loop, clear the picture and the window, then go back to frame 0.

An unpacked frame holds these three parts for each row of tiles, top to bottom:

1. **What each tile does**, 2 bits per tile, lowest bits first, padded to a whole byte. 0 keeps the tile, 1 moves it and 2 redraws it. 3 is not allowed.
2. **Moves**, one byte for each tile marked 1: `(dy + 7) * 15 + (dx + 7)`. The tile is copied from that many pixels away in the *previous* frame. Anything outside the picture is colour 0.
3. **New pixels**, for each tile marked 2, left to right and top to bottom. With 4-bit pixels, the first of each pair is in the low half of the byte.

## Method 2 frames: smart

All the frames are one run of arithmetic-coded bits, from the end of the colours to the end of the file. There are no frame lengths. The encoder and the player guess each answer in the same way, and only the surprises cost space.

### Reading a bit

Every kind of question has its own *chance*, a 16-bit number. The top 12 bits are how likely "yes" is, out of 4096. The low 4 bits count how often it has been used, up to 15. Each one starts at 2048 with a count of 0.

The reader keeps two 32-bit numbers. `code` starts as the first 4 bytes, highest first. `range` starts as `0xFFFFFFFF`. After the last byte of the file, the reader takes zeros.

1. `bound = (range >> 12) * chance`
2. If `code < bound`, the answer is yes, and `range = bound`. Otherwise it is no, `code -= bound` and `range -= bound`.
3. Update the chance. After yes, `chance += ((4096 - chance) * pace) >> 8`. After no, `chance -= (chance * pace) >> 8`. Keep it between 16 and 4080, then add 1 to its count, up to 15.
4. While `range` is below 2^24, shift both numbers left 8 bits and add the next byte to `code`.

`pace` comes from the count: 160, 98, 71, 56, 46, 39, 34, 30, 27, 24, 22, 20, 19, 18, 16, 8.

A *number* of n bits is read highest bit first. Each bit's chance is picked by the bits before it: start with `node = 1`, then `node = node * 2 + bit`.

### One frame

The picture is not rounded up to whole tiles. Tiles at the right and bottom edges are cut short. The picture before frame 0 is all colour 0. In every tile, "old" means the previous frame, and anything outside the picture is colour 0.

Ask **hold**. If yes, the frame is the same as the last one, and it is finished. Otherwise, for each tile, left to right and top to bottom:

1. Ask **still**, using chance `left + 3 * above`. Yes means the tile has not changed. `left` and `above` say what those tiles were: 2 for still, 1 for whole, 0 for anything else or for no tile.
2. Ask **follow**. Yes means the tile moved the same way as the tile to its left. That is (0, 0) at the start of a row or after a still tile. If no, read dx and then dy, as 4-bit numbers with 7 taken off. 15 is not allowed.
3. Ask **whole**, using chance `(left is whole) + 2 * (above is whole) + 4 * follow`. Yes means the whole tile is a copy of the old one, dx and dy pixels away.
4. If no, read each pixel, left to right and top to bottom.

### One pixel

L, U and UL are the pixels to the left, above, and above left, in the new frame. M is the old pixel at (x + dx, y + dy). These ten facts make a number from 0 to 1023, with the first one as the lowest bit:

L = old pixel left of M, U = old pixel above M, UL = old pixel above left of M, L = U, M = L, M = U, U = UL, L = UL, old pixel right of M = M, old pixel below M = M.

Ask in turn whether the pixel is **M**, **L**, **U** or **UL**, skipping any colour already asked about. Each question has its own chance for each of the 1024 numbers.

If all are no, read the colour as a number, with enough bits for every colour. There are 16 sets of chances for this. Use set `(L + U + M) * 16 / (3 * colours)`, rounded down. A colour that does not exist becomes the last colour. That only happens in a damaged file.

## Memory to play one

| Part | Method 1 | Method 2 |
| --- | --- | --- |
| Colour list | 1024 | 1024 |
| Picture | rounded width x rounded height | width x height |
| Working memory | the window: 1024, 4096 or 32768 | 8294 + 32 x colours, with the colours rounded up to a power of 2 |
| Old rows | rounded width x (tile + 7) | width x (tile + 8) |
| State | about 160 | about 160 |

About 3.3 KB more is shared by every animation.
