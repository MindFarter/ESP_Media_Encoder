/* lvv: unpacks .lvv films, one frame at a time. Plain C, no memory allocation, no other library.
 * Part of ESP32_Media_Encoder. MIT licence, (c) 2026 MindFarter. */
#ifndef LVV_H
#define LVV_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LVV_BLOCK 16
#define LVV_REACH 15           /* furthest a block can move between frames */
#define LVV_HEAD_MOST 1024     /* no header is bigger than this */
#define LVV_RECORD_MOST 262144 /* and no record */

/* Kinds of record */
#define LVV_FULL 'K'
#define LVV_CHANGES 'P'
#define LVV_SOUND 'A'
#define LVV_END 'E'

typedef struct {
    uint16_t quick[512]; /* symbol << 4 | length, for codes of up to 9 bits */
    uint8_t count[17];
    uint8_t symbol[256];
} lvv_codes_t;

typedef struct {
    uint16_t w, h;
    uint32_t frame_us, length_ms;
    uint16_t rate;    /* sound samples a second, or 0 */
    uint8_t channels;
    bool live;
    uint16_t quant[2][64]; /* in the order JPEG stores them */
    lvv_codes_t codes[4];
    uint16_t colour[3][720]; /* red, green and blue, clipped and in their RGB565 places, from -228 up */
    uint16_t *pixels; /* w * h, RGB565 */
    uint16_t *before; /* w * (LVV_BLOCK + LVV_REACH): old copies of rows being replaced */
} lvv_t;

/* Called for each row of blocks that changed: rows row * 16 to row * 16 + 15, from x1 to x2. */
typedef void (*lvv_changed_t)(void *user, int row, int x1, int x2);

/* How long a header is, from its first 8 bytes. 0 if this is not an .lvv stream. */
size_t lvv_head_size(const uint8_t *first8);
bool lvv_open(lvv_t *f, const uint8_t *head, size_t size);

/* Unpacks one picture record into f->pixels. False if the data is damaged: carry on from the next full picture. */
bool lvv_picture(lvv_t *f, const uint8_t *data, size_t size, bool full, lvv_changed_t changed, void *user);

/* How a film is put on a panel: how big it is drawn, and which part of it. */
typedef struct {
    int w, h;            /* size on the panel */
    uint32_t step;       /* film pixels for each panel pixel, in 65536ths. Never more than 65536: films are not made smaller */
    uint32_t cut_x, cut_y; /* film that is cut off at the left and the top, in 65536ths of a pixel */
} lvv_fit_t;

/* The biggest size that shows the whole film, or with `full` the one that leaves no bars and cuts off the edges. */
lvv_fit_t lvv_fit(int w, int h, int panel_w, int panel_h, bool full);

/* Draws a part of the film, x1 and y1 up to but not including x2 and y2, at its new size. `part` becomes the part of `to` that changed.
 * `to` is fit->w * fit->h, and `room` is fit->w * 2. */
void lvv_enlarge(const uint16_t *from, int w, int h, uint16_t *to, const lvv_fit_t *fit, int part[4], uint32_t *room);

/* Unpacks a sound record into left and right 16 bit samples. Returns how many pairs, at most `most`. Volume is 0 to 256. */
size_t lvv_sound(const uint8_t *data, size_t size, int16_t *out, size_t most, int volume);

#ifdef __cplusplus
}
#endif

#endif
