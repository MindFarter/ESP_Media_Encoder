/* lva: plays .lva animations. Plain C, no memory allocation, no other library.
 * Part of ESP32_Media_Encoder. MIT licence, (c) 2026 MindFarter. */
#ifndef LVA_H
#define LVA_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LVA_REACH 7 /* furthest a tile can move between frames */

typedef struct {
    const uint8_t *data, *first, *at, *end;
    uint16_t w, h;           /* size to show */
    uint16_t frames, frame;  /* how many, and the next one to decode */
    uint16_t frame_ms;
    uint16_t colours;
    uint16_t stride, rows;   /* size in memory, rounded up to whole tiles */
    uint8_t method;          /* 1 is DEFLATE, 2 is smart */
    uint8_t tile, window_bits, pixel_bits;
    bool looped;
    uint8_t *pixels;         /* stride * rows, one byte each */
    uint8_t *before;         /* old copies of the rows now being replaced */
    uint8_t *window;         /* DEFLATE: the last bytes unpacked */
    uint32_t window_at;
    uint16_t *memory;        /* smart: everything learned so far */
    uint32_t code, range;    /* smart: place in the data */
} lva_t;

/* Called with each changed area, in pixels, last pixel included. */
typedef void (*lva_changed_t)(void *user, int x1, int y1, int x2, int y2);

/* Checks the whole file. Returns false if it is damaged or not an .lva. The data must stay in place. */
bool lva_open(lva_t *a, const void *data, size_t size);

/* Bytes of working memory to give lva_start(), as well as stride * rows bytes for the pixels.
 * The memory must be aligned for uint16_t, as malloc() memory is. */
size_t lva_work_size(const lva_t *a);
void lva_start(lva_t *a, uint8_t *pixels, uint8_t *work);

/* Fills in 256 colours as B, G, R, A, the order LVGL uses. */
void lva_palette(const lva_t *a, uint8_t *out);

/* Decodes the next frame. After the last frame it starts again. Returns false if the data is bad. */
bool lva_next(lva_t *a, lva_changed_t changed, void *user);

#ifdef __cplusplus
}
#endif

#endif
