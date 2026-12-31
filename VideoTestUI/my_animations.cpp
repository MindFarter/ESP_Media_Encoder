/* Made by ESP32_Media_Encoder. https://github.com/MindFarter/ESP32_Media_Encoder
 * Put this file beside the .ino of your LCD Wizard project (LVGL 9).
 * In LCD Wizard: File > Project settings > Your own code > My own code: setup and loop hooks.
 * You do not need to edit it: export it again to change the animations.
 * On ESP-IDF, name it my_animations.c and put it in main/src/.
 */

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


#define LVA_HEADER 32

/* Smart: where each kind of learned chance is kept, counted in uint16_t. */
enum { LVA_GUESS = 0, LVA_STILL = 4096, LVA_WHOLE = 4105, LVA_FOLLOW = 4113, LVA_HOLD, LVA_VECTOR, LVA_FRESH = LVA_VECTOR + 32 };

static uint32_t lva_u16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t lva_u32(const uint8_t *p) { return lva_u16(p) | lva_u16(p + 2) << 16; }

/* ---- Inflate, one frame at a time ---- */

typedef struct {
    uint16_t count[16];
    uint16_t symbol[288];
    uint16_t quick[512]; /* symbol << 4 | length, for codes of up to 9 bits */
} lva_codes_t;

/* Shared by every animation: a frame is always decoded in one go, on LVGL's task. */
static lva_codes_t lva_lengths, lva_distances;

typedef struct {
    lva_t *a;
    const uint8_t *at, *end;
    uint32_t bits;
    int have;       /* bits waiting in `bits` */
    int made_up;    /* zero bytes added after the end */
    int kind;       /* -1 between blocks, 0 stored, 1 compressed */
    uint32_t copy;  /* bytes still to copy from `from` back, or of a stored block */
    uint32_t from;
    bool bad;
} lva_in_t;

static void lva_fill(lva_in_t *s, int n)
{
    while (s->have < n) {
        uint32_t b = 0;
        if (s->at < s->end) b = *s->at++;
        else s->made_up++;
        s->bits |= b << s->have;
        s->have += 8;
    }
}

static uint32_t lva_bits(lva_in_t *s, int n)
{
    lva_fill(s, n);
    uint32_t v = s->bits & ((1u << n) - 1);
    s->bits >>= n;
    s->have -= n;
    /* Looking past the end is normal, using it is not. */
    if (s->made_up * 8 > s->have) s->bad = true;
    return v;
}

static bool lva_make_codes(lva_codes_t *c, const uint8_t *len, int n)
{
    uint16_t start[16];
    uint32_t code = 0;
    int left = 1;
    memset(c->count, 0, sizeof(c->count));
    memset(c->quick, 0, sizeof(c->quick));
    for (int i = 0; i < n; i++) c->count[len[i]]++;
    c->count[0] = 0;
    start[1] = 0;
    for (int l = 1; l < 16; l++) {
        left = left * 2 - c->count[l];
        if (left < 0) return false;
        if (l < 15) start[l + 1] = (uint16_t)(start[l] + c->count[l]);
    }
    for (int i = 0; i < n; i++)
        if (len[i]) c->symbol[start[len[i]]++] = (uint16_t)i;
    int k = 0;
    for (int l = 1; l <= 9; l++, code <<= 1) {
        for (int i = 0; i < c->count[l]; i++, code++, k++) {
            uint32_t r = 0; /* codes arrive first bit first */
            for (int b = 0; b < l; b++) r |= (code >> b & 1) << (l - 1 - b);
            for (; r < 512; r += 1u << l) c->quick[r] = (uint16_t)(c->symbol[k] << 4 | l);
        }
    }
    return true;
}

static int lva_symbol(lva_in_t *s, const lva_codes_t *c)
{
    lva_fill(s, 15);
    uint32_t q = c->quick[s->bits & 511];
    if (q) {
        lva_bits(s, q & 15);
        return (int)(q >> 4);
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= s->bits >> (l - 1) & 1;
        int n = c->count[l];
        if (code - n < first) {
            lva_bits(s, l);
            return c->symbol[index + code - first];
        }
        index += n;
        first = (first + n) << 1;
        code <<= 1;
    }
    s->bad = true;
    return 256;
}

static void lva_block(lva_in_t *s)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t len[320];
    int nl = 288, nd = 30;
    lva_bits(s, 1);
    uint32_t type = lva_bits(s, 2);
    s->kind = 1;
    if (type == 0) {
        lva_bits(s, s->have & 7);
        uint32_t n = lva_bits(s, 16), check = lva_bits(s, 16);
        if ((n ^ check) != 0xffff) s->bad = true;
        s->copy = n;
        s->kind = n ? 0 : -1;
        return;
    }
    if (type == 1) {
        for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        memset(len + 288, 5, 30);
    } else if (type == 2) {
        nl = (int)lva_bits(s, 5) + 257;
        nd = (int)lva_bits(s, 5) + 1;
        int nc = (int)lva_bits(s, 4) + 4, i = 0;
        memset(len, 0, 19);
        for (int j = 0; j < nc; j++) len[order[j]] = (uint8_t)lva_bits(s, 3);
        if (nl > 286 || nd > 30 || !lva_make_codes(&lva_lengths, len, 19)) s->bad = true;
        while (i < nl + nd && !s->bad) {
            int sym = lva_symbol(s, &lva_lengths);
            if (sym < 16) {
                len[i++] = (uint8_t)sym;
                continue;
            }
            uint8_t v = 0;
            int n;
            if (sym == 16) {
                if (i) v = len[i - 1];
                else s->bad = true;
                n = 3 + (int)lva_bits(s, 2);
            } else {
                n = sym == 17 ? 3 + (int)lva_bits(s, 3) : 11 + (int)lva_bits(s, 7);
            }
            if (i + n > nl + nd) s->bad = true;
            else for (; n; n--) len[i++] = v;
        }
    } else {
        s->bad = true;
    }
    if (s->bad || !lva_make_codes(&lva_distances, len + nl, nd) || !lva_make_codes(&lva_lengths, len, nl)) s->bad = true;
}

/* Reads the next n unpacked bytes. */
static bool lva_read(lva_in_t *s, uint8_t *out, uint32_t n)
{
    static const uint16_t len_base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t len_more[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dist_base[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dist_more[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    uint8_t *window = s->a->window;
    uint32_t mask = (1u << s->a->window_bits) - 1, w = s->a->window_at;
    while (n && !s->bad) {
        if (s->kind < 0) {
            lva_block(s);
        } else if (s->copy) {
            uint8_t b = s->kind ? window[(w - s->from) & mask] : (uint8_t)lva_bits(s, 8);
            window[w++ & mask] = b;
            *out++ = b;
            n--;
            if (--s->copy == 0 && s->kind == 0) s->kind = -1;
        } else {
            int sym = lva_symbol(s, &lva_lengths);
            if (sym < 256) {
                window[w++ & mask] = (uint8_t)sym;
                *out++ = (uint8_t)sym;
                n--;
            } else if (sym == 256) {
                s->kind = -1;
            } else if (sym > 285) {
                s->bad = true;
            } else {
                s->copy = len_base[sym - 257] + lva_bits(s, len_more[sym - 257]);
                int d = lva_symbol(s, &lva_distances);
                if (d > 29) s->bad = true;
                else s->from = dist_base[d] + lva_bits(s, dist_more[d]);
                if (s->from > mask + 1) s->bad = true;
            }
        }
    }
    s->a->window_at = w;
    return !s->bad;
}

/* ---- File and frames ---- */

static uint32_t lva_crc(uint32_t crc, const uint8_t *p, size_t n)
{
    static const uint32_t t[16] = {0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
                                   0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
    while (n--) {
        crc ^= *p++;
        crc = crc >> 4 ^ t[crc & 15];
        crc = crc >> 4 ^ t[crc & 15];
    }
    return crc;
}

bool lva_open(lva_t *a, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    memset(a, 0, sizeof(*a));
    if (!p || size < LVA_HEADER || memcmp(p, "LVA1", 4) != 0 || (p[4] != 1 && p[4] != 2) || p[5] != LVA_HEADER) return false;
    a->w = (uint16_t)lva_u16(p + 6);
    a->h = (uint16_t)lva_u16(p + 8);
    a->frames = (uint16_t)lva_u16(p + 10);
    a->frame_ms = (uint16_t)lva_u16(p + 12);
    a->colours = (uint16_t)lva_u16(p + 14);
    a->method = p[4];
    a->tile = p[16];
    a->window_bits = p[17];
    a->pixel_bits = p[18];
    a->looped = p[19] & 1;
    if (!a->w || !a->h || a->w > 1024 || a->h > 1024 || !a->frames || !a->frame_ms) return false;
    if (!a->colours || a->colours > 256) return false;
    if (a->method == 1) {
        if ((a->tile != 4 && a->tile != 8) || a->window_bits < 9 || a->window_bits > 15) return false;
        if (a->pixel_bits != 4 && a->pixel_bits != 8) return false;
    } else if ((a->tile != 8 && a->tile != 16) || a->window_bits || a->pixel_bits) {
        return false;
    }
    if (lva_u32(p + 20) != size || size < LVA_HEADER + a->colours * 4u) return false;
    if (~lva_crc(lva_crc(0xffffffffu, p, 28), p + LVA_HEADER, size - LVA_HEADER) != lva_u32(p + 28)) return false;
    a->stride = a->w;
    a->rows = a->h;
    if (a->method == 1) { /* DEFLATE works in whole tiles */
        a->stride = (uint16_t)((a->w + a->tile - 1) / a->tile * a->tile);
        a->rows = (uint16_t)((a->h + a->tile - 1) / a->tile * a->tile);
    }
    a->data = p;
    a->first = a->at = p + LVA_HEADER + a->colours * 4;
    a->end = p + size;
    return true;
}

/* Smart: how many learned chances there are. */
static size_t lva_chances(const lva_t *a)
{
    size_t n = 1;
    while (n < a->colours) n *= 2;
    return LVA_FRESH + 16 * n;
}

size_t lva_work_size(const lva_t *a)
{
    if (a->method == 2) return lva_chances(a) * 2 + (size_t)a->stride * (a->tile + LVA_REACH + 1);
    return ((size_t)1 << a->window_bits) + (size_t)a->stride * (a->tile + LVA_REACH);
}

void lva_start(lva_t *a, uint8_t *pixels, uint8_t *work)
{
    a->pixels = pixels;
    a->window = work;
    a->memory = (uint16_t *)(void *)work;
    a->before = work + (a->method == 2 ? lva_chances(a) * 2 : (size_t)1 << a->window_bits);
    a->frame = 0;
}

void lva_palette(const lva_t *a, uint8_t *out)
{
    memset(out, 0, 1024);
    memcpy(out, a->data + LVA_HEADER, a->colours * 4u);
}

/* Copies a tile from where it was in the previous frame. */
static void lva_move(lva_t *a, int x0, int y0, int dx, int dy)
{
    int keep = a->tile + LVA_REACH;
    for (int y = y0; y < y0 + a->tile; y++) {
        uint8_t *to = a->pixels + (size_t)y * a->stride + x0;
        int sy = y + dy;
        if (sy < 0 || sy >= a->rows) {
            memset(to, 0, a->tile);
            continue;
        }
        /* Rows down to this one have been replaced already, so read their old copies. */
        const uint8_t *row = sy < y0 + a->tile ? a->before + (size_t)(sy % keep) * a->stride : a->pixels + (size_t)sy * a->stride;
        for (int x = 0; x < a->tile; x++) {
            int sx = x0 + x + dx;
            to[x] = sx < 0 || sx >= a->stride ? 0 : row[sx];
        }
    }
}

/* ---- Changed areas ---- */

typedef struct {
    lva_changed_t changed;
    void *user;
    int x1, y1, x2, y2;
    bool all, some;
} lva_dirty_t;

static void lva_dirty_send(const lva_t *a, lva_dirty_t *d)
{
    if (d->some && d->changed) d->changed(d->user, d->x1, d->y1, d->x2 < a->w ? d->x2 : a->w - 1, d->y2 < a->h ? d->y2 : a->h - 1);
    d->some = false;
}

/* Joins rows of tiles that touch, so LVGL gets a few areas and not hundreds. */
static void lva_dirty(const lva_t *a, lva_dirty_t *d, int x1, int y1, int x2, int y2)
{
    if (d->all) return;
    if (d->some && d->y2 + 1 != y1) lva_dirty_send(a, d);
    if (!d->some) {
        d->x1 = x1;
        d->x2 = x2;
        d->y1 = y1;
        d->some = true;
    }
    if (x1 < d->x1) d->x1 = x1;
    if (x2 > d->x2) d->x2 = x2;
    d->y2 = y2;
}

/* ---- DEFLATE frames ---- */

static bool lva_next_deflate(lva_t *a, lva_dirty_t *dirty)
{
    if (dirty->all) {
        a->window_at = 0;
        memset(a->window, 0, (size_t)1 << a->window_bits);
    }
    uint32_t len = 0;
    for (int shift = 0;; shift += 7) {
        if (a->at >= a->end || shift > 21) return false;
        uint8_t b = *a->at++;
        len |= (uint32_t)(b & 127) << shift;
        if (!(b & 128)) break;
    }
    if (len > (size_t)(a->end - a->at)) return false;
    lva_in_t s;
    memset(&s, 0, sizeof(s));
    s.a = a;
    s.at = a->at;
    s.end = a->at + len;
    s.kind = -1;
    a->at += len;

    int tile = a->tile, cols = a->stride / tile, keep = tile + LVA_REACH;
    for (int y0 = 0; len && y0 < a->rows; y0 += tile) {
        uint8_t modes[64];
        if (!lva_read(&s, modes, (uint32_t)(cols + 3) / 4)) return false;
        for (int y = y0; y < y0 + tile; y++)
            memcpy(a->before + (size_t)(y % keep) * a->stride, a->pixels + (size_t)y * a->stride, a->stride);
        int left = -1, right = 0;
        for (int pass = 1; pass <= 2; pass++) {
            for (int c = 0; c < cols; c++) {
                if ((modes[c / 4] >> (c % 4 * 2) & 3) != pass) continue;
                if (left < 0 || c < left) left = c;
                if (c > right) right = c;
                if (pass == 1) {
                    uint8_t v;
                    if (!lva_read(&s, &v, 1)) return false;
                    lva_move(a, c * tile, y0, v % 15 - LVA_REACH, v / 15 - LVA_REACH);
                } else {
                    uint8_t raw[64];
                    int n = tile * tile;
                    if (!lva_read(&s, raw, (uint32_t)(n * a->pixel_bits / 8))) return false;
                    if (a->pixel_bits == 4)
                        for (int i = n; i--;) raw[i] = raw[i / 2] >> (i % 2 * 4) & 15;
                    for (int y = 0; y < tile; y++)
                        memcpy(a->pixels + (size_t)(y0 + y) * a->stride + c * tile, raw + y * tile, (size_t)tile);
                }
            }
        }
        if (left >= 0) lva_dirty(a, dirty, left * tile, y0, (right + 1) * tile - 1, y0 + tile - 1);
    }
    return true;
}

/* ---- Smart frames ---- */

/* These steps must match engine/src/smart.rs exactly. */

typedef struct {
    const uint8_t *at, *end;
    uint32_t code, range;
} lva_smart_t;

/* Reads one yes or no, and learns from it. A chance is 12 bits, then 4 bits counting its use. */
static inline uint32_t lva_yes(lva_smart_t *s, uint16_t *chance)
{
    static const uint8_t pace[16] = {160, 98, 71, 56, 46, 39, 34, 30, 27, 24, 22, 20, 19, 18, 16, 8};
    uint32_t q = *chance >> 4, n = *chance & 15, bound = (s->range >> 12) * q, yes = s->code < bound;
    if (yes) {
        s->range = bound;
        q += ((4096 - q) * pace[n]) >> 8;
        if (q > 4080) q = 4080;
    } else {
        s->code -= bound;
        s->range -= bound;
        q -= (q * pace[n]) >> 8;
        if (q < 16) q = 16;
    }
    *chance = (uint16_t)(q << 4 | (n < 15 ? n + 1 : 15));
    while (s->range < 1u << 24) {
        s->code = s->code << 8 | (s->at < s->end ? *s->at++ : 0);
        s->range <<= 8;
    }
    return yes;
}

static uint32_t lva_number(lva_smart_t *s, uint16_t *tree, uint32_t size)
{
    uint32_t node = 1;
    while (node < size) node = node * 2 + lva_yes(s, &tree[node]);
    return node - size;
}

/* Copies a row of the previous frame, from (x, y), into out. Outside the picture is 0. */
static void lva_was(const lva_t *a, int x, int y, int y0, int n, uint8_t *out)
{
    int keep = a->tile + LVA_REACH + 1;
    if (y < 0 || y >= a->rows) {
        memset(out, 0, (size_t)n);
        return;
    }
    const uint8_t *row = y < y0 + a->tile ? a->before + (size_t)(y % keep) * a->stride : a->pixels + (size_t)y * a->stride;
    if (x >= 0 && x + n <= a->stride) {
        memcpy(out, row + x, (size_t)n);
        return;
    }
    for (int i = 0; i < n; i++, x++) out[i] = x < 0 || x >= a->stride ? 0 : row[x];
}

static void lva_smart_tile(lva_t *a, lva_smart_t *s, uint32_t size, int x0, int y0, int w, int h, int dx, int dy)
{
    uint16_t(*guess)[4] = (uint16_t(*)[4])(void *)(a->memory + LVA_GUESS);
    uint16_t *fresh = a->memory + LVA_FRESH;
    uint8_t rows[3][18], up[17]; /* old rows above, at and below; and the new row above. Each starts one pixel to the left. */
    uint8_t *old_up = rows[0], *old = rows[1], *old_down = rows[2];
    /* A multiply is quicker than a divide for every new colour: right for every sum up to 765. */
    uint32_t group = (16u << 16) / (3u * a->colours) + 1;
    lva_was(a, x0 + dx - 1, y0 + dy - 1, y0, w + 2, old_up);
    lva_was(a, x0 + dx - 1, y0 + dy, y0, w + 2, old);
    memset(up, 0, sizeof(up));
    if (y0) memcpy(up + !x0, a->pixels + (size_t)(y0 - 1) * a->stride + x0 - !!x0, (size_t)(w + !!x0));
    for (int y = 0; y < h; y++) {
        uint8_t *px = a->pixels + (size_t)(y0 + y) * a->stride + x0;
        lva_was(a, x0 + dx - 1, y0 + y + dy + 1, y0, w + 2, old_down);
        uint32_t l = x0 ? px[-1] : 0, ul = up[0], mid = old[1], old_l = old[0];
        uint32_t next_left = l;
        for (int x = 0; x < w; x++) {
            uint32_t u = up[x + 1], right = old[x + 2], v;
            uint32_t ctx = (uint32_t)(l == old_l) | (uint32_t)(u == old_up[x + 1]) << 1 | (uint32_t)(ul == old_up[x]) << 2 | (uint32_t)(l == u) << 3 |
                           (uint32_t)(mid == l) << 4 | (uint32_t)(mid == u) << 5 | (uint32_t)(u == ul) << 6 | (uint32_t)(l == ul) << 7 |
                           (uint32_t)(right == mid) << 8 | (uint32_t)(old_down[x + 1] == mid) << 9;
            uint16_t *g = guess[ctx];
            if (lva_yes(s, &g[0])) v = mid;
            else if (l != mid && lva_yes(s, &g[1])) v = l;
            else if (u != mid && u != l && lva_yes(s, &g[2])) v = u;
            else if (ul != mid && ul != l && ul != u && lva_yes(s, &g[3])) v = ul;
            else {
                v = lva_number(s, fresh + (((l + u + mid) * group) >> 16) * size, size);
                if (v >= a->colours) v = a->colours - 1u; /* only a damaged file does this */
            }
            px[x] = (uint8_t)v;
            up[x] = (uint8_t)l; /* this row, one to the left, is the row above for the next one */
            l = v;
            ul = u;
            old_l = mid;
            mid = right;
        }
        up[w] = (uint8_t)l;
        up[0] = (uint8_t)next_left;
        uint8_t *spare = old_up;
        old_up = old;
        old = old_down;
        old_down = spare;
    }
}

static bool lva_next_smart(lva_t *a, lva_dirty_t *dirty)
{
    lva_smart_t s;
    if (dirty->all) {
        size_t n = lva_chances(a);
        for (size_t i = 0; i < n; i++) a->memory[i] = 2048 << 4;
        a->code = 0;
        for (int i = 0; i < 4; i++) a->code = a->code << 8 | (a->at < a->end ? *a->at++ : 0);
        a->range = 0xffffffffu;
    }
    s.at = a->at;
    s.end = a->end;
    s.code = a->code;
    s.range = a->range;
    if (!lva_yes(&s, a->memory + LVA_HOLD)) {
        uint8_t above[128];
        uint32_t size = 1;
        int tile = a->tile, keep = tile + LVA_REACH + 1;
        while (size < a->colours) size *= 2;
        memset(above, 0, sizeof(above));
        for (int y0 = 0; y0 < a->rows; y0 += tile) {
            int h = a->rows - y0 < tile ? a->rows - y0 : tile, dx = 0, dy = 0, from = -1, to = 0;
            uint32_t left = 0;
            for (int y = y0; y < y0 + h; y++) memcpy(a->before + (size_t)(y % keep) * a->stride, a->pixels + (size_t)y * a->stride, a->stride);
            for (int x0 = 0, t = 0; x0 < a->stride; x0 += tile, t++) {
                int w = a->stride - x0 < tile ? a->stride - x0 : tile;
                uint32_t up = above[t];
                if (lva_yes(&s, a->memory + LVA_STILL + left + 3 * up)) {
                    left = above[t] = 2;
                    dx = dy = 0;
                    continue;
                }
                uint32_t follow = lva_yes(&s, a->memory + LVA_FOLLOW);
                if (!follow) {
                    dx = (int)lva_number(&s, a->memory + LVA_VECTOR, 16) - LVA_REACH;
                    dy = (int)lva_number(&s, a->memory + LVA_VECTOR + 16, 16) - LVA_REACH;
                    if (dx > LVA_REACH || dy > LVA_REACH) return false;
                }
                left = lva_yes(&s, a->memory + LVA_WHOLE + ((left == 1) | (uint32_t)(up == 1) << 1 | follow << 2));
                above[t] = (uint8_t)left;
                if (left)
                    for (int y = y0; y < y0 + h; y++) lva_was(a, x0 + dx, y + dy, y0, w, a->pixels + (size_t)y * a->stride + x0);
                else lva_smart_tile(a, &s, size, x0, y0, w, h, dx, dy);
                if (from < 0) from = x0;
                to = x0 + w - 1;
            }
            if (from >= 0) lva_dirty(a, dirty, from, y0, to, y0 + h - 1);
        }
    }
    a->at = s.at;
    a->code = s.code;
    a->range = s.range;
    return true;
}

bool lva_next(lva_t *a, lva_changed_t changed, void *user)
{
    lva_dirty_t d;
    memset(&d, 0, sizeof(d));
    d.changed = changed;
    d.user = user;
    if (a->frame == 0 || a->frame >= a->frames) {
        a->frame = 0;
        a->at = a->first;
        memset(a->pixels, 0, (size_t)a->stride * a->rows);
        d.all = d.some = true;
        d.x2 = a->w - 1;
        d.y2 = a->h - 1;
    }
    a->frame++;
    if (!(a->method == 2 ? lva_next_smart(a, &d) : lva_next_deflate(a, &d))) return false;
    lva_dirty_send(a, &d);
    return true;
}

/* An LVGL 9 widget that plays an .lva animation. */
#ifndef LV_LVA_H
#define LV_LVA_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Makes an animation in the middle of `parent`. Touches pass through to the parent.
 * `data` must stay in place while it plays. Returns NULL if the data is bad or memory is short. */
lv_obj_t *lv_lva_create(lv_obj_t *parent, const void *data, size_t size);

void lv_lva_pause(lv_obj_t *obj, bool pause);
void lv_lva_restart(lv_obj_t *obj);

/* Used by the exported file: keeps one animation on a widget that may be built later. */
typedef struct {
    lv_obj_t *anim;
    bool failed;
} lv_lva_slot_t;
void lv_lva_attach(lv_lva_slot_t *slot, lv_obj_t *widget, const void *data, size_t size);

#ifdef __cplusplus
}
#endif

#endif

#include <stdlib.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

typedef struct {
    lva_t lva;
    lv_image_dsc_t image;
    lv_timer_t *timer;
    uint8_t *pixels; /* 256 colours, then the picture */
    uint8_t *work;
} lv_lva_t;

/* Big pictures go in PSRAM when there is some. Small ones stay in the faster memory. */
static uint8_t *lv_lva_memory(size_t size, bool big)
{
#ifdef ESP_PLATFORM
    uint32_t fast = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    return (uint8_t *)heap_caps_malloc_prefer(size, 2, big ? psram : fast, big ? fast : psram);
#else
    (void)big;
    return (uint8_t *)malloc(size);
#endif
}

static void lv_lva_changed(void *user, int x1, int y1, int x2, int y2)
{
    lv_obj_t *obj = (lv_obj_t *)user;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    a.x2 = a.x1 + x2;
    a.y2 = a.y1 + y2;
    a.x1 += x1;
    a.y1 += y1;
    lv_obj_invalidate_area(obj, &a);
}

static void lv_lva_tick(lv_timer_t *t)
{
    lv_obj_t *obj = (lv_obj_t *)lv_timer_get_user_data(t);
    lv_lva_t *p = (lv_lva_t *)lv_obj_get_user_data(obj);
    if (!lv_obj_is_visible(obj)) return;
    if ((!p->lva.looped && p->lva.frame >= p->lva.frames) || !lva_next(&p->lva, lv_lva_changed, obj)) lv_timer_pause(t);
}

static void lv_lva_free(lv_lva_t *p)
{
    if (p->timer) lv_timer_delete(p->timer);
    free(p->pixels);
    free(p->work);
    free(p);
}

static void lv_lva_event(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    lv_lva_t *p = (lv_lva_t *)lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE) {
        lv_lva_free(p);
        return;
    }
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &p->image;
    d.opa = lv_obj_get_style_opa_recursive(obj, LV_PART_MAIN);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    lv_draw_image(lv_event_get_layer(e), &d, &a);
}

lv_obj_t *lv_lva_create(lv_obj_t *parent, const void *data, size_t size)
{
    lv_lva_t *p = (lv_lva_t *)calloc(1, sizeof(lv_lva_t));
    if (!p) return NULL;
    if (!lva_open(&p->lva, data, size)) {
        LV_LOG_WARN("lva: this is not a good .lva animation");
        free(p);
        return NULL;
    }
    size_t area = (size_t)p->lva.stride * p->lva.rows;
    p->pixels = lv_lva_memory(1024 + area, area > 16384);
    p->work = lv_lva_memory(lva_work_size(&p->lva), false);
    lv_obj_t *obj = p->pixels && p->work ? lv_obj_create(parent) : NULL;
    if (!obj) {
        LV_LOG_WARN("lva: not enough memory for this animation");
        lv_lva_free(p);
        return NULL;
    }
    lva_palette(&p->lva, p->pixels);
    lva_start(&p->lva, p->pixels + 1024, p->work);
    p->image.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->image.header.cf = LV_COLOR_FORMAT_I8;
    p->image.header.w = p->lva.w;
    p->image.header.h = p->lva.h;
    p->image.header.stride = p->lva.stride;
    p->image.data = p->pixels;
    p->image.data_size = (uint32_t)(1024 + area);

    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_add_flag(obj, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_size(obj, p->lva.w, p->lva.h);
    lv_obj_center(obj);
    lv_obj_set_user_data(obj, p);
    lv_obj_add_event_cb(obj, lv_lva_event, LV_EVENT_DRAW_MAIN, p);
    lv_obj_add_event_cb(obj, lv_lva_event, LV_EVENT_DELETE, p);
    p->timer = lv_timer_create(lv_lva_tick, p->lva.frame_ms, obj);
    lva_next(&p->lva, NULL, NULL);
    return obj;
}

void lv_lva_pause(lv_obj_t *obj, bool pause)
{
    lv_lva_t *p = (lv_lva_t *)lv_obj_get_user_data(obj);
    if (pause) lv_timer_pause(p->timer);
    else lv_timer_resume(p->timer);
}

void lv_lva_restart(lv_obj_t *obj)
{
    lv_lva_t *p = (lv_lva_t *)lv_obj_get_user_data(obj);
    p->lva.frame = 0;
    lva_next(&p->lva, lv_lva_changed, obj);
    lv_timer_resume(p->timer);
}

static void lv_lva_slot_gone(lv_event_t *e)
{
    ((lv_lva_slot_t *)lv_event_get_user_data(e))->anim = NULL;
}

void lv_lva_attach(lv_lva_slot_t *slot, lv_obj_t *widget, const void *data, size_t size)
{
    if (slot->anim || slot->failed || !widget || !lv_obj_is_valid(widget)) return;
    slot->anim = lv_lva_create(widget, data, size);
    slot->failed = !slot->anim;
    if (slot->anim) lv_obj_add_event_cb(slot->anim, lv_lva_slot_gone, LV_EVENT_DELETE, slot);
}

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


/* Arduino asks for small code. Here speed matters more. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize("O2")
#endif

/* On an ESP32 this runs from the chip's own memory. Both cores share a very small cache for code in flash, and LVGL needs all of it. */
#ifdef ESP_PLATFORM
#include <esp_attr.h>
#define LVV_FAST IRAM_ATTR
#define LVV_NEAR DRAM_ATTR
#else
#define LVV_FAST
#define LVV_NEAR
#endif

/* The sums here must match engine/src/jpeg.rs exactly, because the encoder plans on what the board shows. */

static inline uint8_t lvv_byte(int v) { v = v < 0 ? 0 : v; return (uint8_t)(v > 255 ? 255 : v); }
static uint32_t lvv_u16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t lvv_u32(const uint8_t *p) { return lvv_u16(p) | lvv_u16(p + 2) << 16; }

static uint32_t lvv_crc(uint32_t crc, uint8_t b)
{
    crc ^= b;
    for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    return crc;
}

size_t lvv_head_size(const uint8_t *p)
{
    size_t n = lvv_u16(p + 6);
    return memcmp(p, "LVV1", 4) == 0 && p[4] == 1 && n >= 40 && n <= LVV_HEAD_MOST ? n : 0;
}

bool lvv_open(lvv_t *f, const uint8_t *p, size_t size)
{
    memset(f, 0, sizeof(*f));
    if (size < 40 || lvv_head_size(p) != size) return false;
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; i++) crc = lvv_crc(crc, i >= 36 && i < 40 ? 0 : p[i]);
    if (~crc != lvv_u32(p + 36)) return false;
    f->live = p[5] & 2;
    f->w = (uint16_t)lvv_u16(p + 8);
    f->h = (uint16_t)lvv_u16(p + 10);
    f->frame_us = lvv_u32(p + 12);
    f->length_ms = lvv_u32(p + 20);
    f->rate = (uint16_t)lvv_u16(p + 24);
    f->channels = p[26];
    if (!f->w || !f->h || f->w % LVV_BLOCK || f->h % LVV_BLOCK || f->w > 1024 || f->h > 1024) return false;
    if (f->frame_us < 10000 || f->frame_us > 1000000) return false;
    if (f->rate ? f->channels != 2 || f->rate < 8000 || f->rate > 48000 : f->channels != 0) return false;
    for (int i = 0; i < 720; i++) {
        uint16_t c = lvv_byte(i - 228);
        f->colour[0][i] = (uint16_t)(c >> 3 << 11);
        f->colour[1][i] = (uint16_t)(c >> 2 << 5);
        f->colour[2][i] = c >> 3;
    }
    size_t at = 40;
    if (size < at + 128) return false;
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 64; i++) f->quant[t][i] = p[at++];
    for (int t = 0; t < 4; t++) {
        lvv_codes_t *c = &f->codes[t];
        uint32_t total = 0, code = 0, k = 0;
        if (size < at + 16) return false;
        for (int l = 1; l <= 16; l++) total += c->count[l] = p[at++];
        if (total > 256 || size < at + total) return false;
        memcpy(c->symbol, p + at, total);
        at += total;
        for (int l = 1; l <= 16; l++, code <<= 1) {
            if (code + c->count[l] > 1u << l) return false;
            for (int i = 0; i < c->count[l]; i++, code++, k++)
                if (l <= 9)
                    for (uint32_t j = code << (9 - l); j < (code + 1) << (9 - l); j++) c->quick[j] = (uint16_t)(c->symbol[k] << 4 | l);
        }
    }
    return at == size;
}

/* ---- Bits ---- */

typedef struct {
    const uint8_t *at, *end;
    uint32_t bits; /* the next bits, starting from the top */
    int have;
    int made_up;   /* bits added after the end */
} lvv_in_t;

static inline void lvv_fill(lvv_in_t *s)
{
    while (s->have <= 24) {
        uint32_t b = 0;
        if (s->at < s->end) {
            b = *s->at++;
            if (b == 0xff && s->at < s->end && *s->at == 0) s->at++;
        } else {
            s->made_up += 8;
        }
        s->bits |= b << (24 - s->have);
        s->have += 8;
    }
}

static inline uint32_t lvv_take(lvv_in_t *s, int n)
{
    uint32_t v = s->bits >> (32 - n);
    s->bits <<= n;
    s->have -= n;
    return v;
}

static LVV_FAST int lvv_symbol(lvv_in_t *s, const lvv_codes_t *c)
{
    lvv_fill(s);
    uint32_t q = c->quick[s->bits >> 23];
    if (q) {
        s->bits <<= q & 15;
        s->have -= (int)(q & 15);
        return (int)(q >> 4);
    }
    uint32_t code = 0, first = 0, index = 0;
    for (int l = 1; l <= 16; l++) {
        code = s->bits >> (32 - l);
        uint32_t n = c->count[l];
        if (code < first + n) {
            lvv_take(s, l);
            return c->symbol[(index + code - first) & 255];
        }
        index += n;
        first = (first + n) << 1;
    }
    lvv_take(s, 16); /* not a code: only damaged data does this */
    return 0;
}

/* A number of n bits, stored the JPEG way: small ones are negative. */
static inline int lvv_number(lvv_in_t *s, int n)
{
    if (!n) return 0;
    lvv_fill(s);
    int v = (int)lvv_take(s, n);
    return v < 1 << (n - 1) ? v - (1 << n) + 1 : v;
}

/* ---- One 8 x 8 block ---- */

/* Unsigned, because nonsense from damaged data must wrap and not trip anything. */
#define LVV_MUL(a, b) ((uint32_t)(a) * (uint32_t)(b))
#define LVV_LINE(s0, s1, s2, s3, s4, s5, s6, s7)                                                                        \
    uint32_t p1 = LVV_MUL((uint32_t)(s2) + (uint32_t)(s6), 2217);                                                       \
    uint32_t t2 = p1 + LVV_MUL(s6, -7567), t3 = p1 + LVV_MUL(s2, 3135);                                                 \
    uint32_t t0 = ((uint32_t)(s0) + (uint32_t)(s4)) << 12, t1 = ((uint32_t)(s0) - (uint32_t)(s4)) << 12;                \
    uint32_t e0 = t0 + t3, e3 = t0 - t3, e1 = t1 + t2, e2 = t1 - t2;                                                    \
    uint32_t p3 = (uint32_t)(s7) + (uint32_t)(s3), p4 = (uint32_t)(s5) + (uint32_t)(s1);                                \
    uint32_t q1 = (uint32_t)(s7) + (uint32_t)(s1), q2 = (uint32_t)(s5) + (uint32_t)(s3);                                \
    uint32_t p5 = LVV_MUL(p3 + p4, 4816);                                                                               \
    q1 = p5 + LVV_MUL(q1, -3685), q2 = p5 + LVV_MUL(q2, -10497), p3 = LVV_MUL(p3, -8034), p4 = LVV_MUL(p4, -1597);      \
    uint32_t o0 = LVV_MUL(s1, 6149) + q1 + p4, o1 = LVV_MUL(s3, 12586) + q2 + p3;                                       \
    uint32_t o2 = LVV_MUL(s5, 8410) + q2 + p4, o3 = LVV_MUL(s7, 1223) + q1 + p3;


#define LVV_DOWN                                                                                                        \
    s[0] = (int32_t)(e0 + o0 + 512) >> 10, s[56] = (int32_t)(e0 - o0 + 512) >> 10;                                      \
    s[8] = (int32_t)(e1 + o1 + 512) >> 10, s[48] = (int32_t)(e1 - o1 + 512) >> 10;                                      \
    s[16] = (int32_t)(e2 + o2 + 512) >> 10, s[40] = (int32_t)(e2 - o2 + 512) >> 10;                                     \
    s[24] = (int32_t)(e3 + o3 + 512) >> 10, s[32] = (int32_t)(e3 - o3 + 512) >> 10;
#define LVV_ACROSS                                                                                                      \
    out[0] = lvv_byte((int32_t)(e0 + o0 + round) >> 17), out[7] = lvv_byte((int32_t)(e0 - o0 + round) >> 17);           \
    out[1] = lvv_byte((int32_t)(e1 + o1 + round) >> 17), out[6] = lvv_byte((int32_t)(e1 - o1 + round) >> 17);           \
    out[2] = lvv_byte((int32_t)(e2 + o2 + round) >> 17), out[5] = lvv_byte((int32_t)(e2 - o2 + round) >> 17);           \
    out[3] = lvv_byte((int32_t)(e3 + o3 + round) >> 17), out[4] = lvv_byte((int32_t)(e3 - o3 + round) >> 17);

/* `rows` and `cols` say which rows and columns of c hold anything, one bit each. Most blocks only use the first four,
 * and then half of the sums are left out. The answers are the same. */
static LVV_FAST void lvv_unpack(int32_t *c, uint32_t rows, uint32_t cols, uint8_t *out, int step)
{
    const uint32_t round = 65536u + (128u << 17);
    if (rows <= 1 && cols <= 1) {
        uint8_t v = lvv_byte((int32_t)(((uint32_t)c[0] << 14) + round) >> 17);
        for (int y = 0; y < 8; y++, out += step) memset(out, v, 8);
        return;
    }
    for (int x = 0; x < 8; x++) {
        int32_t *s = c + x;
        if (!(cols >> x & 1)) continue; /* all nothing, before and after */
        if (rows <= 1 || !(s[8] | s[16] | s[24] | s[32] | s[40] | s[48] | s[56])) {
            s[0] = s[8] = s[16] = s[24] = s[32] = s[40] = s[48] = s[56] = (int32_t)((uint32_t)s[0] << 2);
        } else if (rows < 16) {
            LVV_LINE(s[0], s[8], s[16], s[24], 0, 0, 0, 0)
            LVV_DOWN
        } else {
            LVV_LINE(s[0], s[8], s[16], s[24], s[32], s[40], s[48], s[56])
            LVV_DOWN
        }
    }
    for (int y = 0; y < 8; y++, out += step, c += 8) {
        if (cols <= 1) {
            memset(out, lvv_byte((int32_t)(((uint32_t)c[0] << 12) + round) >> 17), 8);
        } else if (cols < 16) {
            LVV_LINE(c[0], c[1], c[2], c[3], 0, 0, 0, 0)
            LVV_ACROSS
        } else {
            LVV_LINE(c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7])
            LVV_ACROSS
        }
    }
}

static LVV_FAST void lvv_block(lvv_t *f, lvv_in_t *s, int kind, int *last, uint8_t *out, int step)
{
    static LVV_NEAR const uint8_t order[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                      35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    int32_t c[64];
    const uint16_t *q = f->quant[kind];
    const lvv_codes_t *ac = &f->codes[kind * 2 + 1];
    uint32_t rows = 1, cols = 1;
    memset(c, 0, sizeof(c));
    *last += lvv_number(s, lvv_symbol(s, &f->codes[kind * 2]) & 15);
    if (*last > 32767 || *last < -32768) *last = 0; /* only damaged data */
    c[0] = *last * q[0];
    for (int i = 1; i < 64; i++) {
        int sym = lvv_symbol(s, ac), n = sym & 15;
        i += sym >> 4;
        if (!n) {
            if (sym != 0xf0) break;
            continue;
        }
        int v = lvv_number(s, n);
        if (i > 63) break;
        c[order[i]] = v * q[i];
        rows |= 1u << (order[i] >> 3);
        cols |= 1u << (order[i] & 7);
    }
    lvv_unpack(c, rows, cols, out, step);
}

/* ---- One 16 x 16 block, straight to RGB565 ---- */

static LVV_FAST void lvv_send(lvv_t *f, lvv_in_t *s, int last[3], int bx, int by)
{
    /* Hides the steps between RGB565 colours. */
    static LVV_NEAR const uint8_t pattern[4][4] = {{0, 4, 1, 5}, {6, 2, 7, 3}, {1, 5, 0, 4}, {7, 3, 6, 2}};
    uint8_t y[256], u[64], v[64];
    lvv_block(f, s, 0, &last[0], y, 16);
    lvv_block(f, s, 0, &last[0], y + 8, 16);
    lvv_block(f, s, 0, &last[0], y + 128, 16);
    lvv_block(f, s, 0, &last[0], y + 136, 16);
    lvv_block(f, s, 1, &last[1], u, 8);
    lvv_block(f, s, 1, &last[2], v, 8);
    const int w = f->w;
    for (int r = 0; r < 16; r += 2) {
        uint16_t *to = f->pixels + (size_t)(by + r) * w + bx;
        const uint8_t *py = y + r * 16, *pu = u + r * 4, *pv = v + r * 4, *d = pattern[r & 2];
        for (int x = 0; x < 16; x += 2, to += 2, py += 2) {
            int cu = *pu++ - 128, cv = *pv++ - 128, e;
            const uint16_t *red = f->colour[0] + 228 + ((cv * 359) >> 8), *green = f->colour[1] + 228 - ((cu * 88 + cv * 183) >> 8), *blue = f->colour[2] + 228 + ((cu * 454) >> 8);
#define LVV_PIXEL(n, l, tone) e = tone; to[n] = red[(l) + e] | green[(l) + (e >> 1)] | blue[(l) + e];
            LVV_PIXEL(0, py[0], d[x & 2])
            LVV_PIXEL(1, py[1], d[(x & 2) + 1])
            LVV_PIXEL(w, py[16], d[(x & 2) + 4])
            LVV_PIXEL(w + 1, py[17], d[(x & 2) + 5])
        }
    }
}

static bool lvv_moves_in(const uint8_t *modes, int row, int cols)
{
    for (int i = row * cols; i < (row + 1) * cols; i++)
        if ((modes[i >> 2] >> ((i & 3) * 2) & 3) == 1) return true;
    return false;
}

static bool lvv_move(lvv_t *f, const uint8_t *modes, const uint8_t *v, const uint8_t *end)
{
    const int keep = LVV_BLOCK + LVV_REACH, w = f->w, cols = w / LVV_BLOCK, rows = f->h / LVV_BLOCK;
    for (int by = 0, i = 0; by < f->h; by += LVV_BLOCK) {
        /* Copying costs time, so only when this row or the next one will look back at it. */
        int row = by / LVV_BLOCK;
        bool here = lvv_moves_in(modes, row, cols);
        if (here || (row + 1 < rows && lvv_moves_in(modes, row + 1, cols))) for (int y = by; y < by + LVV_BLOCK; y++) memcpy(f->before + (size_t)(y % keep) * w, f->pixels + (size_t)y * w, (size_t)w * 2);
        if (!here) { i += cols; continue; }
        for (int bx = 0; bx < w; bx += LVV_BLOCK, i++) {
            if ((modes[i >> 2] >> ((i & 3) * 2) & 3) != 1) continue;
            if (end - v < 2) return false;
            int dx = (int8_t)v[0], dy = (int8_t)v[1], sx = bx + dx, sy = by + dy;
            v += 2;
            if (dx > LVV_REACH || dx < -LVV_REACH || dy > LVV_REACH || dy < -LVV_REACH) return false;
            if (sx < 0 || sy < 0 || sx + LVV_BLOCK > w || sy + LVV_BLOCK > f->h) return false;
            for (int r = 0; r < LVV_BLOCK; r++, sy++) {
                /* Rows down to this one have been replaced already, so read their old copies. */
                const uint16_t *from = sy < by + LVV_BLOCK ? f->before + (size_t)(sy % keep) * w : f->pixels + (size_t)sy * w;
                memcpy(f->pixels + (size_t)(by + r) * w + bx, from + sx, LVV_BLOCK * 2);
            }
        }
    }
    return true;
}

LVV_FAST bool lvv_picture(lvv_t *f, const uint8_t *data, size_t size, bool full, lvv_changed_t changed, void *user)
{
    int cols = f->w / LVV_BLOCK, rows = f->h / LVV_BLOCK, last[3] = {0, 0, 0};
    const uint8_t *modes = data, *end = data + size;
    size_t moved = 0;
    if (!full) {
        size_t n = (size_t)(cols * rows + 3) / 4;
        if (size < n) return false;
        data += n;
        for (int i = 0; i < cols * rows; i++) {
            int m = modes[i >> 2] >> ((i & 3) * 2) & 3;
            if (m == 3) return false;
            moved += m == 1;
        }
        if ((size_t)(end - data) < moved * 2 || (moved && !lvv_move(f, modes, data, end))) return false;
        data += moved * 2;
    }
    lvv_in_t s;
    memset(&s, 0, sizeof(s));
    s.at = data;
    s.end = end;
    for (int row = 0, i = 0; row < rows; row++) {
        int x1 = -1, x2 = 0;
        for (int col = 0; col < cols; col++, i++) {
            int m = full ? 2 : modes[i >> 2] >> ((i & 3) * 2) & 3;
            if (!m) continue;
            if (m == 2) lvv_send(f, &s, last, col * LVV_BLOCK, row * LVV_BLOCK);
            if (x1 < 0) x1 = col * LVV_BLOCK;
            x2 = col * LVV_BLOCK + LVV_BLOCK - 1;
        }
        if (x1 >= 0 && changed) changed(user, row, x1, x2);
    }
    /* Looking past the end is normal, using it is not. */
    return s.made_up <= s.have;
}

lvv_fit_t lvv_fit(int w, int h, int panel_w, int panel_h, bool full)
{
    lvv_fit_t f;
    uint32_t wide = ((uint32_t)w << 16) / (uint32_t)panel_w, high = ((uint32_t)h << 16) / (uint32_t)panel_h;
    f.step = (wide < high) == full ? wide : high;
    if (f.step > 65536) f.step = 65536;
    if (f.step < 1) f.step = 1;
    uint32_t fw = ((uint32_t)w << 16) / f.step, fh = ((uint32_t)h << 16) / f.step;
    f.w = fw < (uint32_t)panel_w ? (int)fw : panel_w;
    f.h = fh < (uint32_t)panel_h ? (int)fh : panel_h;
    f.cut_x = (((uint32_t)w << 16) - (uint32_t)f.w * f.step) / 2;
    f.cut_y = (((uint32_t)h << 16) - (uint32_t)f.h * f.step) / 2;
    return f;
}

/* Which panel pixels look at film pixels a up to b. One more on each side, because neighbours are mixed. */
static void lvv_reach(int a, int b, uint32_t cut, uint32_t step, int most, int *from, int *to)
{
    int64_t first = ((int64_t)(a - 1) * 65536 - cut) / step - 1, last = ((int64_t)(b + 1) * 65536 - cut) / step + 2;
    *from = first < 0 ? 0 : first > most ? most : (int)first;
    *to = last < *from ? *from : last > most ? most : (int)last;
}

LVV_FAST void lvv_enlarge(const uint16_t *from, int w, int h, uint16_t *to, const lvv_fit_t *fit, int part[4], uint32_t *room)
{
    if (fit->step == 65536 && !fit->cut_x && !fit->cut_y) {
        for (int y = part[1]; y < part[3]; y++) memcpy(to + (size_t)y * fit->w + part[0], from + (size_t)y * w + part[0], (size_t)(part[2] - part[0]) * 2);
        return;
    }
    const uint32_t apart = 0x07e0f81f; /* green in the top half, so all three colours can be mixed at once */
    const uint32_t each = 1u | 1u << 11 | 1u << 21; /* one of each colour */
    /* Always rounding down would make the picture duller, and blue most of all. This spreads the rounding over 16 pixels. */
    static LVV_NEAR const uint8_t spread[4][4] = { { 1, 17, 5, 21 }, { 25, 9, 29, 13 }, { 7, 23, 3, 19 }, { 31, 15, 27, 11 } };
    int x1, x2, y1, y2, have[2] = { -1, -1 };
    lvv_reach(part[0], part[2], fit->cut_x, fit->step, fit->w, &x1, &x2);
    lvv_reach(part[1], part[3], fit->cut_y, fit->step, fit->h, &y1, &y2);
    for (int y = y1; y < y2; y++) {
        int32_t at = (int32_t)(fit->cut_y + (uint32_t)y * fit->step + fit->step / 2) - 32768;
        if (at < 0) at = 0;
        int row = at >> 16, below = row + 1 < h ? row + 1 : row;
        uint32_t part_y = (uint32_t)at >> 11 & 31, *line[2];
        for (int k = 0; k < 2; k++) { /* each film row is stretched once, and used for the panel rows on both sides of it */
            int r = k ? below : row;
            uint32_t *l = line[k] = room + (r & 1) * fit->w;
            if (have[r & 1] == r) continue;
            have[r & 1] = r;
            const uint16_t *s = from + (size_t)r * w;
            uint32_t p = fit->cut_x + (uint32_t)x1 * fit->step + fit->step / 2;
            for (int x = x1; x < x2; x++, p += fit->step) {
                uint32_t q = p < 32768 ? 0 : p - 32768, i = q >> 16, m = q >> 11 & 31;
                uint32_t a = s[i], b = s[i + 1 < (uint32_t)w ? i + 1 : i];
                a = (a | a << 16) & apart;
                b = (b | b << 16) & apart;
                l[x] = ((a * (32 - m) + b * m + each * 16) >> 5) & apart;
            }
        }
        uint16_t *o = to + (size_t)y * fit->w;
        const uint8_t *add = spread[y & 3];
        for (int x = x1; x < x2; x++) {
            uint32_t c = ((line[0][x] * (32 - part_y) + line[1][x] * part_y + each * add[x & 3]) >> 5) & apart;
            o[x] = (uint16_t)(c | c >> 16);
        }
    }
    part[0] = x1;
    part[1] = y1;
    part[2] = x2;
    part[3] = y2;
}

size_t lvv_sound(const uint8_t *data, size_t size, int16_t *out, size_t most, int volume)
{
    static const int16_t steps[89] = {7,    8,    9,    10,   11,   12,   13,   14,   16,   17,   19,   21,   23,    25,    28,    31,    34,    37,
                                      41,   45,   50,   55,   60,   66,   73,   80,   88,   97,   107,  118,  130,   143,   157,   173,   190,   209,
                                      230,  253,  279,  307,  337,  371,  408,  449,  494,  544,  598,  658,  724,   796,   876,   963,   1060,  1166,
                                      1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,  4428,  4871,  5358,  5894,  6484,
                                      7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static const int8_t turn[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    if (size < 8) return 0;
    size_t n = size - 8 < most ? size - 8 : most;
    for (int c = 0; c < 2; c++) {
        int now = (int16_t)lvv_u16(data + c * 4), step = data[c * 4 + 2] > 88 ? 88 : data[c * 4 + 2];
        for (size_t i = 0; i < n; i++) {
            int code = data[8 + i] >> (c * 4) & 15, s = steps[step], d = s >> 3;
            if (code & 4) d += s;
            if (code & 2) d += s >> 1;
            if (code & 1) d += s >> 2;
            now += code & 8 ? -d : d;
            if (now > 32767) now = 32767;
            if (now < -32768) now = -32768;
            step += turn[code & 7];
            if (step < 0) step = 0;
            if (step > 88) step = 88;
            out[i * 2 + (size_t)c] = (int16_t)((now * volume) >> 8);
        }
    }
    return n;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

/* Plays films from the ESP32_Media_Encoder Library on an ESP32 with PSRAM, over Wi-Fi. LVGL 9. */
#ifndef LVV_PLAYER_H
#define LVV_PLAYER_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *code;     /* lets this board in, written by the exporter */
    const char *computer; /* its address, or "" to find it on the network */
    uint16_t port;
    int8_t bclk, lrclk, din; /* pins of an I2S sound chip, or -1 for no sound */
} lvv_player_setup_t;

/* Call this again and again from the same task as LVGL. It never waits, and may be called before the panel exists.
 * It shows the film list on `panel`, and films play there. Your own code or LCD Wizard connects the Wi-Fi. */
void lvv_player_run(lv_obj_t *panel, const lvv_player_setup_t *setup);

/* For your own buttons. Safe to call at any time. */
void lvv_player_play(const char *id, uint32_t ms);
void lvv_player_pause(bool pause);
void lvv_player_skip(int seconds);
void lvv_player_volume(int percent);
void lvv_player_stop(void);
void lvv_player_full(bool full); /* true: no black bars, the edges are cut off. false: the whole film */

#ifdef __cplusplus
}
#endif

#endif


/* Four things happen at once here:
 *   net    fetches the film into `ring` from the computer or the SD card, sends the "what am I doing" line, and takes orders
 *   play   unpacks records from `ring` when the clock says so
 *   sound  feeds the sound chip from `pcm`. What it has played is the clock, so sound never stutters for a picture
 *   LVGL   copies finished pictures and draws the buttons, inside lvv_player_run() */

#ifdef ESP_PLATFORM

#ifdef ARDUINO
#include <Arduino.h> /* has to come before the network headers, which define names it also uses */
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <unistd.h>

#ifndef LVV_NO_SOUND
#include <driver/i2s_std.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_reg.h>
#include <soc/gpio_sig_map.h>
#endif

/* LCD Wizard's own code, when the project has these parts. Weak, so a project without them still builds.
 * The bus lock matters most: the card can be on the same wires as the screen, and only one may talk at a time. */
#ifdef __cplusplus
extern "C" {
#endif
void panel_bus_take(void) __attribute__((weak));
void panel_bus_give(void) __attribute__((weak));
bool card_present(void) __attribute__((weak));
bool card_going(void) __attribute__((weak));
uint32_t card_rev(void) __attribute__((weak));
bool audio_is_playing(void) __attribute__((weak));
void audio_stop(void) __attribute__((weak));
#ifdef __cplusplus
}
#endif

#define LVV_FILMS 50
#define LVV_CARD_MOST 0x70000000u /* 1.8 GB. Places in a file are signed 32-bit numbers here */
#define LVV_PCM 24576u          /* sound waiting to be played, in left and right pairs. */
#define LVV_CHUNK 256           /* pairs handed to the sound chip at a time */
#define LVV_LAG (6 * 240 + LVV_CHUNK) /* pairs that are taken but not heard yet */
#define LVV_READY_MS 1500       /* have this much before starting */

typedef struct { char id[16], name[64]; uint32_t length_ms, at_ms; } lvv_film_t;
typedef struct { char what, id[16]; int32_t n; } lvv_order_t;
typedef struct { char id[16], file[80]; uint32_t length_ms, at_ms; uint16_t w, h; } lvv_card_t;
enum { LVV_NO_WIFI, LVV_LOOKING, LVV_READY, LVV_BAD_CODE, LVV_NO_MEMORY, LVV_NO_FILM, LVV_CARD_GONE, LVV_BAD_FILM }; /* from LVV_NO_MEMORY on, shown for a few seconds */
enum { LVV_HTTP, LVV_HEAD, LVV_HEAD_REST, LVV_RECORD, LVV_DATA };

static struct {
    lvv_player_setup_t setup;
    QueueHandle_t orders;
    SemaphoreHandle_t lock; /* films and pcm */
    TaskHandle_t play;
    char id[13];

    /* net */
    struct in_addr computer;
    bool found;
    int sock, stage, fails;
    uint8_t *into;
    uint32_t need, got;
    uint8_t head[LVV_HEAD_MOST];
    uint32_t head_size;
    uint32_t w_at;      /* where the next record goes in ring */
    uint32_t claim;     /* room taken by the record that is arriving */
    uint32_t last_kind, last_at; /* newest whole record, to carry on after a break */
    bool catching_up;
    int64_t heard_from, asked, listed, retry_at;
    volatile int status;
    volatile uint32_t received_ms;
    volatile bool complete;
    char film[16];
    uint32_t start_ms;
    int64_t problem_at;

    /* the SD card */
    lvv_card_t *cards, *card; /* what is on it, and the one that is playing */
    uint32_t card_count, card_seen;
    const char *card_root;
    int64_t card_looked;
    int file;
    volatile bool card_busy, card_listing, card_out;

    /* the film */
    lvv_t *f;
    uint8_t *ring;
    uint32_t ring_size, r_at;
    volatile uint32_t used;
    volatile bool active, quit, playing, paused, waiting, ended, lost;
    volatile uint32_t now_ms, length_ms, late;
    volatile int32_t volume;

    /* sound */
    int16_t *pcm, *spare;
    volatile uint32_t pushed, taken, base_ms;
    volatile bool sound_wanted, sound_open, sound_failed;

    /* handing pictures to LVGL: 0 play has it, 1 ready, 2 LVGL is copying */
    volatile int picture;
    volatile bool no_room;       /* LVGL had no memory for its copy */
    uint16_t x1[64], x2[64];

    /* LVGL */
    lvv_film_t *films, *incoming;
    volatile uint32_t film_count, films_version;
    uint32_t shown_version;
    uint16_t *front;
    size_t front_size;
    lv_image_dsc_t image;
    uint32_t *room;              /* two rows, for enlarging */
    lvv_fit_t fit;
    uint16_t film_w, film_h;     /* what fit was worked out for */
    bool fit_full;
    uint32_t unpack_us, copy_us; /* time spent since the start, to see what a board spends its time on */
    volatile bool full;          /* fill the panel, even if the edges are cut off */
    volatile bool again;         /* draw the same picture again, at its new size */
    lv_obj_t *root, *screen, *list, *top, *middle, *bar, *note, *title, *time, *loud, *play_button, *full_button, *track, *line, *knob;
    uint32_t touched, held;      /* when a finger was last seen, and when it let go of the line */
    int32_t held_ms;             /* where on the line it is or was, or -1 */
    volatile unsigned panel_w, panel_h;
} lvv_p;

#define LVV_WASTE 4000 /* pixels that may be drawn for nothing to save a piece */

static void *lvv_big(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static bool lvv_swap(volatile int *v, int from, int to) { return __atomic_compare_exchange_n(v, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static uint32_t lvv_word(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- Sound ---- */

#ifdef LVV_NO_SOUND
#ifndef LVV_OWN_SOUND
static bool lvv_sound_open(int rate) { (void)rate; return false; }
static bool lvv_sound_write(const int16_t *pairs, size_t n) { (void)pairs; (void)n; return false; }
static void lvv_sound_close(void) {}
#else /* you supply these three, for a sound chip that needs its own setup */
bool lvv_sound_open(int rate);
bool lvv_sound_write(const int16_t *pairs, size_t n);
void lvv_sound_close(void);
#endif
#else
static i2s_chan_handle_t lvv_i2s;
static uint32_t lvv_pin_was[3];

/* The pins may belong to LCD Wizard's own music player. Remember what drove them, and give them back afterwards. */
static bool lvv_sound_open(int rate)
{
    const int pins[3] = { lvv_p.setup.bclk, lvv_p.setup.lrclk, lvv_p.setup.din };
    if (pins[0] < 0) return false;
    for (int i = 0; i < 3; i++) lvv_pin_was[i] = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * pins[i]);
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    if (i2s_new_channel(&channel, &lvv_i2s, NULL) != ESP_OK) return false;
    i2s_std_config_t c;
    memset(&c, 0, sizeof(c));
    i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG((uint32_t)rate);
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    c.clk_cfg = clock;
    c.slot_cfg = slot;
    c.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    c.gpio_cfg.bclk = (gpio_num_t)pins[0];
    c.gpio_cfg.ws = (gpio_num_t)pins[1];
    c.gpio_cfg.dout = (gpio_num_t)pins[2];
    c.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(lvv_i2s, &c) == ESP_OK && i2s_channel_enable(lvv_i2s) == ESP_OK) return true;
    i2s_del_channel(lvv_i2s);
    return false;
}

static bool lvv_sound_write(const int16_t *pairs, size_t n)
{
    size_t done;
    return i2s_channel_write(lvv_i2s, pairs, n * 4, &done, 500) == ESP_OK;
}

static void lvv_sound_close(void)
{
    const int pins[3] = { lvv_p.setup.bclk, lvv_p.setup.lrclk, lvv_p.setup.din };
    i2s_channel_disable(lvv_i2s);
    i2s_del_channel(lvv_i2s);
    for (int i = 0; i < 3; i++) {
        uint32_t signal = lvv_pin_was[i] & GPIO_FUNC0_OUT_SEL_V;
        if (signal != SIG_GPIO_OUT_IDX) esp_rom_gpio_connect_out_signal((uint32_t)pins[i], signal, lvv_pin_was[i] & GPIO_FUNC0_OUT_INV_SEL, false);
    }
}
#endif

static void lvv_sound_task(void *unused)
{
    (void)unused;
    static int16_t out[LVV_CHUNK * 2];
    for (;;) {
        if (lvv_p.sound_wanted && !lvv_p.sound_open && !lvv_p.sound_failed) {
            /* LCD Wizard's music player has the same sound chip. Let it finish first, so it cannot take our pins away. */
            if (audio_is_playing && audio_stop && audio_is_playing()) {
                audio_stop();
                for (int i = 0; i < 200 && audio_is_playing(); i++) vTaskDelay(pdMS_TO_TICKS(10) + 1);
            }
            if (lvv_sound_open(lvv_p.f->rate)) lvv_p.sound_open = true;
            else lvv_p.sound_failed = true;
        } else if (!lvv_p.sound_wanted && lvv_p.sound_open) {
            lvv_sound_close();
            lvv_p.sound_open = false;
        }
        uint32_t n = 0;
        if (lvv_p.sound_open && lvv_p.playing && !lvv_p.paused) {
            int32_t v = lvv_p.volume * lvv_p.volume * 256 / 10000; /* ears hear steps this way as even */
            xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
            n = lvv_p.pushed - lvv_p.taken;
            if (n > LVV_CHUNK) n = LVV_CHUNK;
            for (uint32_t i = 0; i < n; i++) {
                const int16_t *s = &lvv_p.pcm[(lvv_p.taken + i) % LVV_PCM * 2];
                out[i * 2] = (int16_t)(s[0] * v >> 8);
                out[i * 2 + 1] = (int16_t)(s[1] * v >> 8);
            }
            lvv_p.taken = lvv_p.taken + n;
            xSemaphoreGive(lvv_p.lock);
        }
        if (n && !lvv_sound_write(out, n)) { /* a sound chip that has stopped must not stop the picture */
            lvv_sound_close();
            lvv_p.sound_failed = true;
            lvv_p.sound_open = false;
        }
        if (!n) vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
}

/* Adds sound, or silence when `from` is NULL. False when there is no room yet. */
static bool lvv_push(const int16_t *from, uint32_t n)
{
    if (LVV_PCM - (lvv_p.pushed - lvv_p.taken) < n) return false;
    for (uint32_t i = 0; i < n; i++) {
        int16_t *s = &lvv_p.pcm[(lvv_p.pushed + i) % LVV_PCM * 2];
        s[0] = from ? from[i * 2] : 0;
        s[1] = from ? from[i * 2 + 1] : 0;
    }
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    lvv_p.pushed = lvv_p.pushed + n;
    xSemaphoreGive(lvv_p.lock);
    return true;
}

/* ---- Playing ---- */

static uint32_t lvv_sound_end(void) { return lvv_p.base_ms + (uint32_t)((uint64_t)lvv_p.pushed * 1000 / lvv_p.f->rate); }

/* Makes sure there is sound up to `ms`, so the clock always gets there. */
static void lvv_cover(uint32_t ms)
{
    while (lvv_p.sound_open && lvv_sound_end() < ms && lvv_push(NULL, LVV_CHUNK)) {}
}

static const uint8_t *lvv_next(void)
{
    if (lvv_p.used && lvv_word(lvv_p.ring + lvv_p.r_at) == 0) { /* the rest of the ring was too short for a record */
        __atomic_sub_fetch(&lvv_p.used, lvv_p.ring_size - lvv_p.r_at, __ATOMIC_ACQ_REL);
        lvv_p.r_at = 0;
    }
    return lvv_p.used ? lvv_p.ring + lvv_p.r_at : NULL;
}

static void lvv_done_with(const uint8_t *r)
{
    uint32_t n = (8 + (lvv_word(r) >> 8) + 3) & ~3u;
    lvv_p.r_at = lvv_p.r_at + n == lvv_p.ring_size ? 0 : lvv_p.r_at + n;
    __atomic_sub_fetch(&lvv_p.used, n, __ATOMIC_ACQ_REL);
}

static void lvv_changed(void *user, int row, int x1, int x2)
{
    (void)user;
    if (x1 < lvv_p.x1[row]) lvv_p.x1[row] = (uint16_t)x1;
    if (x2 >= lvv_p.x2[row]) lvv_p.x2[row] = (uint16_t)(x2 + 1);
}

static void lvv_play_film(void)
{
    lvv_t *f = lvv_p.f;
    uint32_t frame_ms = f->frame_us / 1000, hidden = 0;
    int64_t then = esp_timer_get_time(), silent_us = 0;
    bool begun = false, skipping = true, live = f->live, drawn = false;
    lvv_p.waiting = true;
    while (!lvv_p.quit) {
        int64_t t = esp_timer_get_time();
        if (begun && !lvv_p.paused && !lvv_p.waiting) silent_us += t - then;
        then = t;
        if (lvv_p.lost) lvv_p.lost = false, skipping = true;
        if (lvv_p.again && drawn && !lvv_p.picture) {
            lvv_p.again = false;
            for (int i = 0; i < f->h / 16; i++) lvv_p.x1[i] = 0, lvv_p.x2[i] = f->w;
            __atomic_store_n(&lvv_p.picture, 1, __ATOMIC_RELEASE);
        }
        const uint8_t *r = lvv_next();
        if (lvv_p.paused && begun && !live) { vTaskDelay(pdMS_TO_TICKS(20) + 1); continue; }
        if (!r) {
            if (!live) lvv_p.waiting = true;
            vTaskDelay(pdMS_TO_TICKS(5) + 1);
            continue;
        }
        uint8_t kind = r[0];
        uint32_t size = lvv_word(r) >> 8, at = lvv_word(r + 4);
        if (lvv_p.waiting) {
            bool ready = live || lvv_p.complete || lvv_p.received_ms >= at + LVV_READY_MS || lvv_p.used > lvv_p.ring_size / 5 * 3;
            if (!ready) { vTaskDelay(pdMS_TO_TICKS(10) + 1); continue; }
            lvv_p.waiting = false;
        }
        if (!begun) {
            begun = true;
            silent_us = 0;
            lvv_p.base_ms = at;
        }
        uint32_t heard = lvv_p.taken > LVV_LAG ? lvv_p.taken - LVV_LAG : 0;
        uint32_t now = lvv_p.base_ms + (lvv_p.sound_open ? (uint32_t)((uint64_t)heard * 1000 / f->rate) : (uint32_t)(silent_us / 1000));
        lvv_p.now_ms = live ? at : now;

        if (kind == LVV_SOUND) {
            if (lvv_p.sound_open) {
                lvv_cover(at > 40 ? at - 40 : 0);
                if (LVV_PCM - (lvv_p.pushed - lvv_p.taken) < 1024) { vTaskDelay(pdMS_TO_TICKS(5) + 1); continue; }
                lvv_push(lvv_p.spare, (uint32_t)lvv_sound(r + 8, size, lvv_p.spare, 1024, 256));
            }
            lvv_done_with(r);
            continue;
        }
        if (!live && now < at) {
            lvv_cover(at + 100);
            vTaskDelay(pdMS_TO_TICKS(at - now < 10 ? at - now : 10) + 1);
            continue;
        }
        if (kind == LVV_END) {
            lvv_done_with(r);
            lvv_p.ended = true;
            break;
        }
        uint32_t behind = live ? 0 : now - at;
        if (behind > 1000 && !skipping) skipping = true;
        if (live && lvv_p.paused) skipping = true;
        if (skipping && (kind != LVV_FULL || lvv_p.paused)) { lvv_done_with(r); continue; }

        /* Give LVGL a moment to take the last picture. If it is too busy, this one is drawn over it. */
        for (int i = 0; i < 25 && lvv_p.picture == 1 && behind < frame_ms; i++) vTaskDelay(1);
        if (!lvv_swap(&lvv_p.picture, 1, 0)) while (lvv_p.picture == 2) vTaskDelay(1);
        int64_t begun_at = esp_timer_get_time();
        skipping = !lvv_picture(f, r + 8, size, kind == LVV_FULL, lvv_changed, NULL);
        lvv_p.unpack_us += (uint32_t)(esp_timer_get_time() - begun_at);
        lvv_done_with(r);
        if (skipping || (behind > frame_ms * 3 / 2 && ++hidden < 4)) {
            lvv_p.late = lvv_p.late + 1;
        } else {
            hidden = 0;
            drawn = true;
            __atomic_store_n(&lvv_p.picture, 1, __ATOMIC_RELEASE);
        }
        vTaskDelay(1); /* other tasks on this core need a turn, however busy the film is */
    }
}

static void lvv_play_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        lvv_play_film();
        lvv_p.playing = false;
    }
}

/* ---- SD card ---- */

/* Everything that touches the card goes between these two. False when there is no card to touch. */
static bool lvv_card_take(void)
{
    lvv_p.card_busy = true;
    if (lvv_p.card_out || (card_present && !card_present())) {
        lvv_p.card_busy = false;
        return false;
    }
    if (panel_bus_take) panel_bus_take();
    return true;
}

static void lvv_card_give(void)
{
    if (panel_bus_give) panel_bus_give();
    lvv_p.card_busy = false;
}

static void lvv_card_close(void)
{
    if (lvv_p.file < 0) return;
    if (panel_bus_take) panel_bus_take(); /* even when the card has gone: this only lets go of it */
    close(lvv_p.file);
    if (panel_bus_give) panel_bus_give();
    lvv_p.file = -1;
}

/* Reads at a place in the open film, or on from the last one when `at` is -1. */
static int lvv_card_read(int32_t at, void *into, size_t n)
{
    if (lvv_p.file < 0 || !lvv_card_take()) return -1;
    int got = at >= 0 && lseek(lvv_p.file, (off_t)at, SEEK_SET) < 0 ? -1 : (int)read(lvv_p.file, into, n);
    lvv_card_give();
    return got;
}

static void lvv_card_path(char *out, size_t most, const char *file)
{
    snprintf(out, most, "%s/films/%s", lvv_p.card_root, file);
}

static bool lvv_card_open(void)
{
    char path[112];
    lvv_card_path(path, sizeof(path), lvv_p.card->file);
    if (!lvv_card_take()) return false;
    lvv_p.file = open(path, O_RDONLY);
    lvv_card_give();
    return lvv_p.file >= 0;
}

/* Goes to the last full picture before `ms`, using the list at the end of the film. */
static bool lvv_card_go(uint32_t ms)
{
    const uint8_t *h = lvv_p.head;
    uint32_t list = lvv_word(h + 28), from = lvv_p.head_size;
    uint8_t e[12];
    if (lvv_word(h + 32) || list > LVV_CARD_MOST || lvv_card_read((int32_t)list, e, 8) != 8 || memcmp(e, "IDX1", 4) != 0) return false;
    for (uint32_t low = 0, high = lvv_word(e + 4); low < high;) {
        uint32_t mid = low + (high - low) / 2;
        if (mid > 0xffffffu || lvv_card_read((int32_t)(list + 8 + mid * 12), e, 12) != 12) return false;
        if (lvv_word(e) <= ms) {
            from = lvv_word(e + 4);
            low = mid + 1;
        } else high = mid;
    }
    if (from < lvv_p.head_size || from >= list || !lvv_card_take()) return false;
    bool ok = lseek(lvv_p.file, (off_t)from, SEEK_SET) >= 0;
    lvv_card_give();
    return ok;
}

/* Finds the films on the card, and where each was left. */
static void lvv_card_look(void)
{
    static const char *const roots[] = { "/sd", "/sdcard" };
    char path[112];
    DIR *d = NULL;
    lvv_p.card_count = 0;
    for (int i = 0; i < 2 && !d; i++) {
        lvv_p.card_root = roots[i];
        lvv_card_path(path, sizeof(path), "");
        path[strlen(path) - 1] = 0;
        if (!lvv_card_take()) return;
        d = opendir(path);
        lvv_p.card_listing = d != NULL; /* LCD Wizard has to wait for this one too */
        lvv_card_give();
    }
    if (!d) return;
    while (lvv_p.card_count < LVV_FILMS) {
        lvv_card_t *c = &lvv_p.cards[lvv_p.card_count];
        if (!lvv_card_take()) break;
        struct dirent *e = readdir(d);
        size_t n = e ? strlen(e->d_name) : 0;
        bool film = n > 4 && n < sizeof(c->file) && e->d_name[0] != '.' && strcasecmp(e->d_name + n - 4, ".lvv") == 0;
        if (film) memcpy(c->file, e->d_name, n + 1);
        lvv_card_give();
        if (!e) break;
        if (!film) continue;
        uint8_t h[40];
        lvv_card_path(path, sizeof(path), c->file);
        if (!lvv_card_take()) break;
        int f = open(path, O_RDONLY);
        bool ok = f >= 0 && read(f, h, sizeof(h)) == (ssize_t)sizeof(h) && lvv_head_size(h) != 0;
        if (f >= 0) close(f);
        lvv_card_give();
        if (!ok) continue;
        uint32_t mark = 2166136261u; /* a short name for the file that stays the same */
        for (const char *p = c->file; *p; p++) mark = (mark ^ (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 16777619u; /* cards ignore capitals */
        snprintf(c->id, sizeof(c->id), "sd%08lx", (unsigned long)mark);
        c->w = (uint16_t)(h[8] | h[9] << 8);
        c->h = (uint16_t)(h[10] | h[11] << 8);
        c->length_ms = lvv_word(h + 20);
        c->at_ms = 0;
        lvv_p.card_count++;
    }
    if (panel_bus_take) panel_bus_take();
    closedir(d);
    if (panel_bus_give) panel_bus_give();
    lvv_p.card_listing = false;

    lvv_card_path(path, sizeof(path), "places.txt");
    if (!lvv_card_take()) return;
    FILE *f = fopen(path, "r");
    char line[48], id[16];
    unsigned long at;
    while (f && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%15s %lu", id, &at) != 2) continue;
        for (uint32_t i = 0; i < lvv_p.card_count; i++)
            if (strcmp(lvv_p.cards[i].id, id) == 0 && at < lvv_p.cards[i].length_ms) lvv_p.cards[i].at_ms = (uint32_t)at;
    }
    if (f) fclose(f);
    lvv_card_give();
}

/* Remembers where a film from the card was left. */
static void lvv_keep_place(void)
{
    if (!lvv_p.active || !lvv_p.card || !lvv_p.head_size) return;
    uint32_t at = lvv_p.now_ms;
    if (lvv_p.ended || at < 10000 || at + 15000 > lvv_p.length_ms) at = 0;
    if (at == lvv_p.card->at_ms) return;
    lvv_p.card->at_ms = at;
    char path[112];
    lvv_card_path(path, sizeof(path), "places.txt");
    if (!lvv_card_take()) return;
    FILE *f = fopen(path, "w");
    for (uint32_t i = 0; f && i < lvv_p.card_count; i++)
        if (lvv_p.cards[i].at_ms) fprintf(f, "%s %lu\n", lvv_p.cards[i].id, (unsigned long)lvv_p.cards[i].at_ms);
    if (f) fclose(f);
    lvv_card_give();
}

/* ---- Network ---- */

static void lvv_hang_up(void)
{
    lvv_card_close();
    if (lvv_p.sock >= 0) close(lvv_p.sock);
    lvv_p.sock = -1;
    lvv_p.claim = 0;
}

static void lvv_expect(int stage, uint8_t *into, uint32_t need)
{
    lvv_p.stage = stage;
    lvv_p.into = into;
    lvv_p.need = need;
    lvv_p.got = 0;
}

static bool lvv_online(esp_netif_ip_info_t *ip)
{
    esp_netif_t *n = esp_netif_get_default_netif();
    return n && esp_netif_is_netif_up(n) && esp_netif_get_ip_info(n, ip) == ESP_OK && ip->ip.addr != 0;
}

/* Shouts on the network, and waits half a second for the encoder to answer. */
static bool lvv_find(const esp_netif_ip_info_t *ip)
{
    if (lvv_p.setup.computer[0]) return inet_aton(lvv_p.setup.computer, &lvv_p.computer) != 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return false;
    int yes = 1;
    struct timeval wait = { 0, 500000 };
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    struct sockaddr_in to, from;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(lvv_p.setup.port);
    const char hello[] = "ESP32_Media_Encoder?";
    /* Some routers pass only one of these two on. */
    to.sin_addr.s_addr = ip->ip.addr | ~ip->netmask.addr;
    sendto(s, hello, sizeof(hello) - 1, 0, (struct sockaddr *)&to, sizeof(to));
    to.sin_addr.s_addr = 0xffffffffu;
    sendto(s, hello, sizeof(hello) - 1, 0, (struct sockaddr *)&to, sizeof(to));
    char answer[32];
    socklen_t n = sizeof(from);
    bool ok = recvfrom(s, answer, sizeof(answer), 0, (struct sockaddr *)&from, &n) == 20 && memcmp(answer, "ESP32_Media_Encoder!", 20) == 0;
    if (ok) lvv_p.computer = from.sin_addr;
    close(s);
    return ok;
}

/* Connects and sends a request. Returns the socket, or -1. */
static int lvv_dial(const char *request)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(lvv_p.setup.port);
    to.sin_addr = lvv_p.computer;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    int bad = connect(s, (struct sockaddr *)&to, sizeof(to));
    if (bad && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval wait = { 2, 0 };
        socklen_t n = sizeof(bad);
        if (select(s + 1, NULL, &w, NULL, &wait) != 1 || getsockopt(s, SOL_SOCKET, SO_ERROR, &bad, &n)) bad = 1;
    }
    size_t n = strlen(request);
    if (bad || send(s, request, n, 0) != (ssize_t)n) {
        close(s);
        return -1;
    }
    return s;
}

/* A short question to the encoder. Returns the length of the answer, or -1 for no answer and -2 for a refusal. */
static int lvv_ask(const char *request, char *out, size_t most)
{
    int s = lvv_dial(request);
    if (s < 0) return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
    struct timeval wait = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    size_t n = 0;
    ssize_t k;
    while (n < most - 1 && (k = recv(s, out + n, most - 1 - n, 0)) > 0) n += (size_t)k;
    close(s);
    out[n] = 0;
    char *text = strstr(out, "\r\n\r\n");
    if (!text) return -1;
    if (strncmp(out + 8, " 200", 4) != 0) return -2;
    n -= (size_t)(text + 4 - out);
    memmove(out, text + 4, n + 1);
    return (int)n;
}

static void lvv_free_film(void)
{
    free(lvv_p.ring);
    free(lvv_p.pcm);
    free(lvv_p.spare);
    if (lvv_p.f) {
        free(lvv_p.f->pixels);
        free(lvv_p.f->before);
    }
    free(lvv_p.f);
    lvv_p.ring = NULL;
    lvv_p.pcm = lvv_p.spare = NULL;
    lvv_p.f = NULL;
}

static void lvv_end_film(void)
{
    lvv_hang_up();
    lvv_p.quit = true;
    lvv_p.sound_wanted = false;
    while (lvv_p.playing || lvv_p.sound_open) vTaskDelay(1);
    if (!lvv_swap(&lvv_p.picture, 1, 0)) while (lvv_p.picture == 2) vTaskDelay(1);
    lvv_free_film();
    lvv_p.quit = false;
    lvv_p.no_room = false;
    lvv_p.ended = false;
    lvv_p.waiting = false;
    lvv_p.paused = false;
    lvv_p.active = false;
    lvv_p.film[0] = 0;
    lvv_p.card = NULL;
}

static void lvv_problem(int what)
{
    lvv_p.status = what;
    lvv_p.problem_at = esp_timer_get_time();
}

static void lvv_begin_film(const char *id, uint32_t ms)
{
    lvv_end_film();
    lvv_p.f = (lvv_t *)heap_caps_malloc_prefer(sizeof(lvv_t), 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!lvv_p.f) {
        lvv_problem(LVV_NO_MEMORY);
        return;
    }
    memset(lvv_p.f, 0, sizeof(lvv_t)); /* it may be freed again before the film has opened */
    strncpy(lvv_p.film, id, sizeof(lvv_p.film) - 1);
    for (uint32_t i = 0; i < lvv_p.card_count; i++) if (strcmp(lvv_p.cards[i].id, id) == 0) lvv_p.card = &lvv_p.cards[i];
    lvv_p.start_ms = ms;
    lvv_p.now_ms = ms;
    lvv_p.r_at = lvv_p.w_at = lvv_p.head_size = lvv_p.last_kind = 0;
    lvv_p.used = 0;
    lvv_p.late = 0;
    lvv_p.received_ms = 0;
    lvv_p.length_ms = 0;
    lvv_p.complete = false;
    lvv_p.lost = false;
    lvv_p.fails = 0;
    lvv_p.retry_at = 0;
    lvv_p.status = LVV_READY;
    lvv_p.active = true;
}

/* The header is here: get the memory this film needs, and start the player. */
static bool lvv_got_head(void)
{
    if (lvv_p.head_size) return true; /* carrying on after a break */
    lvv_t *f = lvv_p.f;
    if (!lvv_open(f, lvv_p.head, lvv_p.need)) return false;
    lvv_p.head_size = lvv_p.need;
    lvv_p.length_ms = f->length_ms;
    f->pixels = (uint16_t *)lvv_big((size_t)f->w * f->h * 2);
    f->before = (uint16_t *)heap_caps_malloc_prefer((size_t)f->w * (LVV_BLOCK + LVV_REACH) * 2, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (f->rate) {
        lvv_p.pcm = (int16_t *)lvv_big(LVV_PCM * 4);
        lvv_p.spare = (int16_t *)lvv_big(1024 * 4);
    }
    /* As much as the board can spare, up to a megabyte: about ten seconds of film. LVGL's copy of the picture comes later and has to fit too. */
    size_t room = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), others = (size_t)lvv_p.panel_w * lvv_p.panel_h * 2 + 240 * 1024;
    lvv_p.ring_size = room > others + (1u << 20) ? 1u << 20 : room > others + 262144 ? (uint32_t)(room - others) & ~4095u : 262144;
    lvv_p.ring = (uint8_t *)lvv_big(lvv_p.ring_size);
    if (!lvv_p.ring || !f->pixels || !f->before || (f->rate && (!lvv_p.pcm || !lvv_p.spare))) {
        lvv_p.status = LVV_NO_MEMORY;
        return false;
    }
    memset(f->pixels, 0, (size_t)f->w * f->h * 2);
    memset(lvv_p.x1, 0xff, sizeof(lvv_p.x1));
    memset(lvv_p.x2, 0, sizeof(lvv_p.x2));
    lvv_p.pushed = 0;
    lvv_p.taken = 0;
    lvv_p.sound_failed = false;
    lvv_p.sound_wanted = f->rate != 0;
    while (lvv_p.sound_wanted && !lvv_p.sound_open && !lvv_p.sound_failed) vTaskDelay(1);
    lvv_p.playing = true;
    xTaskNotifyGive(lvv_p.play);
    return true;
}

/* Finds room in the ring for the record whose first 8 bytes are in head. 1 yes, 0 not yet, -1 it is nonsense. */
static int lvv_make_room(void)
{
    uint32_t kind = lvv_p.head[0], size = lvv_word(lvv_p.head) >> 8, n = (8 + size + 3) & ~3u;
    if ((kind != LVV_FULL && kind != LVV_CHANGES && kind != LVV_SOUND && kind != LVV_END) || size > LVV_RECORD_MOST || n > lvv_p.ring_size / 2) return -1;
    uint32_t tail = lvv_p.ring_size - lvv_p.w_at, pad = tail < n ? tail : 0;
    if (lvv_p.ring_size - lvv_p.used < pad + n) return 0;
    if (pad) {
        memset(lvv_p.ring + lvv_p.w_at, 0, 4);
        lvv_p.w_at = 0;
        __atomic_add_fetch(&lvv_p.used, pad, __ATOMIC_ACQ_REL);
    }
    lvv_p.claim = n;
    memcpy(lvv_p.ring + lvv_p.w_at, lvv_p.head, 8);
    lvv_expect(LVV_DATA, lvv_p.ring + lvv_p.w_at + 8, size);
    return 1;
}

static void lvv_keep_record(void)
{
    uint32_t kind = lvv_p.head[0], at = lvv_word(lvv_p.head + 4);
    lvv_expect(LVV_RECORD, lvv_p.head, 8);
    if (lvv_p.catching_up) { /* already have it, up to the last one that arrived whole */
        if (kind == lvv_p.last_kind && at == lvv_p.last_at) lvv_p.catching_up = false;
        else if (at > lvv_p.last_at + 2000) {
            lvv_p.catching_up = false;
            lvv_p.lost = true;
        }
        lvv_p.claim = 0;
        return;
    }
    lvv_p.last_kind = kind;
    lvv_p.last_at = at;
    if (kind != LVV_SOUND) lvv_p.received_ms = at;
    if (kind == LVV_END) lvv_p.complete = true;
    lvv_p.w_at = lvv_p.w_at + lvv_p.claim == lvv_p.ring_size ? 0 : lvv_p.w_at + lvv_p.claim;
    __atomic_add_fetch(&lvv_p.used, lvv_p.claim, __ATOMIC_ACQ_REL);
    lvv_p.claim = 0;
}

/* The bytes that were expected have arrived. False if the stream makes no sense. */
static bool lvv_arrived(void)
{
    switch (lvv_p.stage) {
    case LVV_HTTP: { /* the reply header, one byte at a time until its empty line */
        uint32_t n = lvv_p.got;
        if (n >= 4 && memcmp(lvv_p.head + n - 4, "\r\n\r\n", 4) == 0) {
            if (strncmp((char *)lvv_p.head + 8, " 200", 4) != 0) {
                if (strncmp((char *)lvv_p.head + 8, " 404", 4) == 0) lvv_p.status = LVV_NO_FILM;
                return false;
            }
            lvv_expect(LVV_HEAD, lvv_p.head, 8);
            return true;
        }
        lvv_p.need++;
        return n < 512;
    }
    case LVV_HEAD: {
        uint32_t n = (uint32_t)lvv_head_size(lvv_p.head);
        if (!n) return false;
        lvv_p.stage = LVV_HEAD_REST;
        lvv_p.need = n;
        return true;
    }
    case LVV_HEAD_REST:
        if (!lvv_got_head() || (lvv_p.card && !lvv_card_go(lvv_p.start_ms))) return false;
        lvv_expect(LVV_RECORD, lvv_p.head, 8);
        return true;
    case LVV_RECORD:
        return lvv_make_room() >= 0;
    default:
        lvv_keep_record();
        return true;
    }
}

/* Takes what has arrived. False when the connection is no use any more. */
static bool lvv_pull(void)
{
    for (int turns = 0; turns < 64 && !lvv_p.complete; turns++) {
        while (lvv_p.got == lvv_p.need) {
            int stage = lvv_p.stage;
            if (!lvv_arrived()) return false;
            if (stage == LVV_RECORD && lvv_p.stage == LVV_RECORD) { /* the ring is full, which is good */
                lvv_p.heard_from = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(20) + 1);
                return true;
            }
            if (lvv_p.complete) return true;
        }
        if (lvv_p.card) {
            /* Small bites, so the screen gets its turn on the wires in between. */
            uint32_t left = lvv_p.need - lvv_p.got;
            int k = lvv_card_read(-1, lvv_p.into + lvv_p.got, left < 8192 ? left : 8192);
            if (k <= 0) return false;
            lvv_p.got += (uint32_t)k;
            /* Flat out until there is enough to start, then gently, so unpacking gets most of the time. */
            if (lvv_p.received_ms > lvv_p.start_ms + LVV_READY_MS) vTaskDelay(pdMS_TO_TICKS(k > 2048 ? 12 : 1) + 1);
            else if (k > 2048) vTaskDelay(1);
            continue;
        }
        ssize_t n = recv(lvv_p.sock, lvv_p.into + lvv_p.got, lvv_p.need - lvv_p.got, MSG_DONTWAIT);
        if (n > 0) {
            lvv_p.got += (uint32_t)n;
            lvv_p.heard_from = esp_timer_get_time();
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            return false;
        } else {
            if (esp_timer_get_time() - lvv_p.heard_from > 8000000) return false; /* the Wi-Fi dropped without a word */
            fd_set r;
            FD_ZERO(&r);
            FD_SET(lvv_p.sock, &r);
            struct timeval wait = { 0, 20000 };
            select(lvv_p.sock + 1, &r, NULL, NULL, &wait);
            return true;
        }
    }
    vTaskDelay(1);
    return true;
}

static void lvv_fetch(void)
{
    int64_t t = esp_timer_get_time();
    if (lvv_p.card) {
        if (lvv_p.file < 0) lvv_expect(LVV_HEAD, lvv_p.head, 8);
        if (!lvv_p.card_out && (lvv_p.file >= 0 || lvv_card_open()) && lvv_pull()) return;
        int why = lvv_p.status == LVV_NO_MEMORY ? LVV_NO_MEMORY : lvv_p.card_out || (card_present && !card_present()) ? LVV_CARD_GONE : LVV_BAD_FILM;
        lvv_end_film();
        lvv_problem(why);
        return;
    }
    if (lvv_p.sock < 0) {
        if (t < lvv_p.retry_at) { vTaskDelay(pdMS_TO_TICKS(20) + 1); return; }
        /* After a break, go back a little: the stream restarts at a full picture, and what is already here is skipped. */
        bool again = lvv_p.last_kind != 0 && !lvv_p.f->live;
        uint32_t ms = !again ? lvv_p.start_ms : lvv_p.last_at > 600 ? lvv_p.last_at - 600 : 0;
        char q[160];
        snprintf(q, sizeof(q), "GET /stream/%s?code=%s&ms=%lu HTTP/1.0\r\n\r\n", lvv_p.film, lvv_p.setup.code, (unsigned long)ms);
        lvv_p.catching_up = again;
        lvv_p.sock = lvv_dial(q);
        lvv_p.heard_from = t;
        lvv_expect(LVV_HTTP, lvv_p.head, 1);
    }
    uint32_t before = lvv_p.last_at;
    if (lvv_p.sock >= 0 && lvv_pull()) {
        if (lvv_p.last_at != before) lvv_p.fails = 0;
        return;
    }
    lvv_hang_up();
    lvv_p.retry_at = esp_timer_get_time() + 1000000;
    if (lvv_p.status == LVV_NO_FILM || lvv_p.status == LVV_NO_MEMORY || (++lvv_p.fails > 5 && !lvv_p.head_size)) {
        int why = lvv_p.status == LVV_READY ? LVV_NO_FILM : lvv_p.status;
        lvv_end_film();
        lvv_problem(why);
    }
}

static void lvv_obey(const lvv_order_t *o)
{
    int32_t v = o->n;
    switch (o->what) {
    case 'p': lvv_keep_place(); lvv_begin_film(o->id, (uint32_t)v); break;
    case 'k': /* to a place, or by an amount when id is set */
        if (!lvv_p.active || (lvv_p.f && lvv_p.f->live)) break;
        if (o->id[0]) v += (int32_t)lvv_p.now_ms;
        if (v < 0) v = 0;
        if (lvv_p.head_size && (uint32_t)v + 1000 > lvv_p.f->length_ms) v = lvv_p.f->length_ms > 1000 ? (int32_t)lvv_p.f->length_ms - 1000 : 0;
        char id[16];
        memcpy(id, lvv_p.film, sizeof(id));
        lvv_begin_film(id, (uint32_t)v);
        break;
    case 'z':
        lvv_p.paused = v != 0;
        if (v) lvv_keep_place();
        break;
    case 'v': lvv_p.volume = v < 0 ? 0 : v > 100 ? 100 : v; break;
    case 's': lvv_keep_place(); lvv_end_film(); break;
    }
}

/* Orders from the Library page come back as words. */
static void lvv_obey_words(const char *w)
{
    lvv_order_t o;
    memset(&o, 0, sizeof(o));
    unsigned long n = 0;
    if (sscanf(w, "play %15s %lu", o.id, &n) == 2) o.what = 'p';
    else if (sscanf(w, "seek %lu", &n) == 1) o.what = 'k';
    else if (sscanf(w, "volume %lu", &n) == 1) o.what = 'v';
    else if (strcmp(w, "pause") == 0) o.what = 'z', n = 1;
    else if (strcmp(w, "resume") == 0) o.what = 'z';
    else if (strcmp(w, "stop") == 0) o.what = 's';
    else return;
    o.n = (int32_t)n;
    lvv_obey(&o);
}

static void lvv_tell(char *text, size_t most)
{
    const char *state = !lvv_p.active ? "ready" : lvv_p.ended ? "ended" : lvv_p.paused ? "paused" : lvv_p.waiting || !lvv_p.playing ? "loading" : "playing";
    uint32_t now = lvv_p.now_ms, ahead = lvv_p.active && lvv_p.received_ms > now ? lvv_p.received_ms - now : 0;
    char q[256];
    snprintf(q, sizeof(q), "GET /board?code=%s&id=%s&film=%s&state=%s&ms=%lu&ahead=%lu&late=%lu&volume=%ld HTTP/1.0\r\n\r\n", lvv_p.setup.code, lvv_p.id, lvv_p.film,
             state, (unsigned long)now, (unsigned long)ahead, (unsigned long)lvv_p.late, (long)lvv_p.volume);
    int n = lvv_ask(q, text, most);
    if (n == -2) {
        lvv_p.status = LVV_BAD_CODE;
        lvv_p.found = false;
    } else if (n < 0) {
        if (!lvv_p.active || lvv_p.card) lvv_p.found = false; /* it may have a new address, and waiting for it would hold up a film from the card */
    } else {
        if (lvv_p.status == LVV_LOOKING || lvv_p.status == LVV_BAD_CODE || lvv_p.status == LVV_NO_WIFI) lvv_p.status = LVV_READY;
        lvv_obey_words(text);
    }
}

/* Makes the list on the panel: films on the card first, then what the computer said, if it was asked. */
static void lvv_make_list(char *text)
{
    uint32_t n = 0;
    memset(lvv_p.incoming, 0, sizeof(lvv_film_t) * LVV_FILMS);
    for (uint32_t i = 0; i < lvv_p.card_count; i++) {
        const lvv_card_t *c = &lvv_p.cards[i];
        if (c->w > lvv_p.panel_w || c->h > lvv_p.panel_h) continue;
        lvv_film_t *f = &lvv_p.incoming[n++];
        memcpy(f->id, c->id, sizeof(f->id));
        snprintf(f->name, sizeof(f->name), "SD: %.*s", (int)strlen(c->file) - 4, c->file);
        f->length_ms = c->length_ms;
        f->at_ms = c->at_ms;
    }
    for (char *l = text, *end; l && n < LVV_FILMS && (end = strchr(l, '\n')) != NULL; l = end + 1) {
        *end = 0;
        lvv_film_t *f = &lvv_p.incoming[n];
        unsigned long len = 0, at = 0;
        if (sscanf(l, "%15[^\t]\t%lu\t%lu\t%63[^\n]", f->id, &len, &at, f->name) < 3) continue;
        f->length_ms = (uint32_t)len;
        f->at_ms = (uint32_t)at;
        n++;
    }
    if (n == lvv_p.film_count && (n || lvv_p.films_version || !text) && memcmp(lvv_p.films, lvv_p.incoming, sizeof(lvv_film_t) * LVV_FILMS) == 0) return;
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    memcpy(lvv_p.films, lvv_p.incoming, sizeof(lvv_film_t) * LVV_FILMS);
    lvv_p.film_count = n;
    lvv_p.films_version = lvv_p.films_version + 1;
    xSemaphoreGive(lvv_p.lock);
}

static void lvv_fetch_list(char *text, size_t most)
{
    char q[128];
    snprintf(q, sizeof(q), "GET /films?code=%s&w=%u&h=%u HTTP/1.0\r\n\r\n", lvv_p.setup.code, lvv_p.panel_w, lvv_p.panel_h);
    if (lvv_ask(q, text, most) >= 0) lvv_make_list(text);
}

/* Between films: looks at the card when it is put in, and now and then in case films were added to it. */
static void lvv_watch_card(void)
{
    int64_t t = esp_timer_get_time();
    if (lvv_p.card_out && card_present && card_present() && !(card_going && card_going())) lvv_p.card_out = false;
    uint32_t here = card_present ? (card_present() ? 1 + (card_rev ? card_rev() : 0) : 0) : 1;
    if (here == lvv_p.card_seen && t - lvv_p.card_looked < 30000000) return;
    lvv_p.card_seen = here;
    lvv_p.card_looked = t;
    lvv_card_look();
    lvv_p.listed = 0; /* the computer's films are added again on the next turn */
    if (!lvv_p.found) lvv_make_list(NULL);
}

/* A wait that ends at once when somebody presses something. */
static void lvv_rest(uint32_t ms)
{
    lvv_order_t o;
    xQueuePeek(lvv_p.orders, &o, pdMS_TO_TICKS(ms));
}

static void lvv_net_task(void *unused)
{
    (void)unused;
    const size_t most = 5120;
    char *text = (char *)lvv_big(most);
    for (;;) {
        lvv_order_t o;
        while (xQueueReceive(lvv_p.orders, &o, 0) == pdTRUE) lvv_obey(&o);
        if (lvv_p.no_room) {
            lvv_end_film();
            lvv_problem(LVV_NO_MEMORY);
        }
        int64_t t = esp_timer_get_time();
        esp_netif_ip_info_t ip;
        bool online = lvv_online(&ip);
        if (lvv_p.status >= LVV_NO_MEMORY && !lvv_p.active && t - lvv_p.problem_at > 4000000) lvv_p.status = lvv_p.found ? LVV_READY : LVV_LOOKING;
        if (!lvv_p.active && lvv_p.panel_w) lvv_watch_card();
        if (lvv_p.card) {
            if (online && !lvv_p.found && t - lvv_p.asked > 5000000) {
                lvv_p.found = lvv_find(&ip); /* so the computer can pause it too */
                lvv_p.asked = lvv_p.found ? 0 : t;
            }
            if (online && lvv_p.found && (t - lvv_p.asked > 1000000 || lvv_p.ended)) {
                lvv_tell(text, most);
                lvv_p.asked = esp_timer_get_time();
                if (!lvv_p.card) continue; /* it was told to do something else */
            }
            if (lvv_p.ended) {
                lvv_keep_place();
                lvv_end_film();
                lvv_make_list(NULL);
                lvv_p.listed = 0;
            } else if (!lvv_p.complete) {
                lvv_fetch();
            } else {
                lvv_card_close();
                lvv_rest(30);
            }
        } else if (!online) {
            /* What has already arrived keeps playing. */
            lvv_hang_up();
            if (!lvv_p.active) {
                if (lvv_p.found) lvv_make_list(NULL);
                lvv_p.found = false;
                if (lvv_p.status < LVV_NO_MEMORY) lvv_p.status = LVV_NO_WIFI;
            }
            lvv_rest(100);
        } else if (!lvv_p.found) {
            if (lvv_p.status == LVV_NO_WIFI) lvv_p.status = LVV_LOOKING;
            lvv_p.found = lvv_find(&ip);
            lvv_p.asked = lvv_p.listed = 0;
            if (!lvv_p.found && !lvv_p.active && lvv_p.status != LVV_BAD_CODE && lvv_p.status < LVV_NO_MEMORY) {
                lvv_p.status = LVV_LOOKING;
                lvv_make_list(NULL);
            }
            if (!lvv_p.found || lvv_p.status == LVV_BAD_CODE) lvv_rest(1500);
            if (lvv_p.found) lvv_tell(text, most);
        } else {
            if (t - lvv_p.asked > 1000000 || lvv_p.ended) {
                lvv_p.asked = t;
                lvv_tell(text, most);
            }
            if (lvv_p.ended) lvv_end_film();
            if (!lvv_p.active && lvv_p.found && t - lvv_p.listed > 5000000) {
                lvv_p.listed = t;
                lvv_fetch_list(text, most);
            }
            if (lvv_p.active && !lvv_p.card && !lvv_p.complete) lvv_fetch();
            else if (!lvv_p.card) {
                lvv_hang_up();
                lvv_rest(30);
            }
        }
    }
}

/* ---- Buttons and the picture, on LVGL's own task ---- */

static void lvv_give(char what, const char *id, int32_t n)
{
    lvv_order_t o;
    memset(&o, 0, sizeof(o));
    o.what = what;
    o.n = n;
    if (id) strncpy(o.id, id, sizeof(o.id) - 1);
    if (lvv_p.orders) xQueueSend(lvv_p.orders, &o, 0);
}

void lvv_player_play(const char *id, uint32_t ms) { lvv_give('p', id, (int32_t)ms); }
void lvv_player_pause(bool pause) { lvv_give('z', NULL, pause); }
void lvv_player_skip(int seconds) { lvv_give('k', "by", seconds * 1000); }
void lvv_player_volume(int percent) { lvv_give('v', NULL, percent); }
void lvv_player_stop(void) { lvv_give('s', NULL, 0); }
void lvv_player_full(bool full)
{
    lvv_p.full = full;
    lvv_p.again = true;
}

static void lvv_text(lv_obj_t *label, const char *text)
{
#if LV_USE_LABEL
    if (label && strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
#else
    (void)label;
    (void)text;
#endif
}

static lv_obj_t *lvv_label(lv_obj_t *parent, const char *text)
{
#if LV_USE_LABEL
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    return l;
#else
    (void)parent;
    (void)text;
    return NULL;
#endif
}

static lv_obj_t *lvv_box(lv_obj_t *parent, int w, int h, uint32_t colour)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static void lvv_hide(lv_obj_t *o, bool hide)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == hide) return;
    if (hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void lvv_buttons(bool show)
{
    lvv_hide(lvv_p.top, !show);
    lvv_hide(lvv_p.middle, !show);
    lvv_hide(lvv_p.bar, !show);
}

/* What the buttons do */
enum { LVV_DO_SHOW, LVV_DO_FILMS, LVV_DO_BACK, LVV_DO_PAUSE, LVV_DO_ON, LVV_DO_QUIETER, LVV_DO_LOUDER, LVV_DO_FULL, LVV_DO_FILM = 100 };

static void lvv_touch(lv_event_t *e)
{
    intptr_t what = (intptr_t)lv_event_get_user_data(e);
    lvv_p.touched = lv_tick_get();
    if (what == LVV_DO_SHOW) lvv_buttons(lv_obj_has_flag(lvv_p.bar, LV_OBJ_FLAG_HIDDEN));
    else if (what == LVV_DO_FILMS) lvv_player_stop();
    else if (what == LVV_DO_BACK) lvv_player_skip(-10);
    else if (what == LVV_DO_PAUSE) lvv_player_pause(!lvv_p.paused);
    else if (what == LVV_DO_ON) lvv_player_skip(10);
    else if (what == LVV_DO_QUIETER) lvv_player_volume(lvv_p.volume - 10);
    else if (what == LVV_DO_LOUDER) lvv_player_volume(lvv_p.volume + 10);
    else if (what == LVV_DO_FULL) {
        lvv_player_full(!lvv_p.full);
        lv_obj_invalidate(lvv_p.full_button);
    } else if (what >= LVV_DO_FILM) {
        xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
        lvv_film_t f = lvv_p.films[what - LVV_DO_FILM];
        xSemaphoreGive(lvv_p.lock);
        lvv_player_play(f.id, f.at_ms);
    }
}

/* The line: touch it or drag along it, and the film goes there when the finger lets go. */
static void lvv_drag(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return; /* being drawn is an event too */
    lvv_p.touched = lv_tick_get();
    if (code == LV_EVENT_PRESS_LOST) lvv_p.held_ms = -1;
    if (!lvv_p.length_ms || !lv_indev_active()) return;
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_area_t a;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_obj_get_coords(lvv_p.track, &a);
        int32_t wide = a.x2 - a.x1, at = p.x < a.x1 ? 0 : p.x > a.x2 ? wide : p.x - a.x1;
        lvv_p.held_ms = (int32_t)((uint64_t)lvv_p.length_ms * (uint32_t)at / (uint32_t)(wide + 1));
        lvv_p.held = 0;
    } else if (code == LV_EVENT_RELEASED && lvv_p.held_ms >= 0) {
        lvv_give('k', NULL, lvv_p.held_ms);
        lvv_p.held = lv_tick_get() | 1;
    }
}

/* The signs on the buttons are drawn here, because a project's own font may not have them. */
static void lvv_mark(lv_layer_t *layer, int x, int y, int w, int h)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_white();
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(layer, &d, &a);
}

static void lvv_sign(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords((lv_obj_t *)lv_event_get_target(e), &a);
    int x = (a.x1 + a.x2 + 1) / 2, y = (a.y1 + a.y2 + 1) / 2, r = (a.y2 - a.y1 + 1) / 4;
    intptr_t what = (intptr_t)lv_event_get_user_data(e);
    if (what == LVV_DO_PAUSE && lvv_p.paused) { /* a triangle */
        for (int i = -r; i < r; i++) lvv_mark(l, x - r * 2 / 3, y + i, 2 + (r - (i < 0 ? -i : i + 1)) * 7 / 4, 1);
    } else if (what == LVV_DO_PAUSE) {
        lvv_mark(l, x - r * 3 / 4, y - r, r / 2 + 1, r * 2);
        lvv_mark(l, x + r / 4, y - r, r / 2 + 1, r * 2);
    } else if (what == LVV_DO_FILMS) { /* an arrow to the left */
        for (int i = -r; i <= r; i++) lvv_mark(l, x - r / 2 + (i < 0 ? -i : i) - 1, y + i, 3, 1);
    } else if (what == LVV_DO_QUIETER || what == LVV_DO_LOUDER) {
        lvv_mark(l, x - r + 1, y - 1, r * 2 - 1, 3);
        if (what == LVV_DO_LOUDER) lvv_mark(l, x - 1, y - r + 1, 3, r * 2 - 1);
    } else if (what == LVV_DO_FULL) { /* four corners, pointing out, or in when it is full already */
        int far = r + 2, arm = r - 1;
        for (int i = 0; i < 4; i++) {
            int right = i & 1, low = i >> 1, cx = right ? x + far - 2 : x - far, cy = low ? y + far - 2 : y - far;
            if (lvv_p.full) cx += right ? 1 - arm : arm - 1, cy += low ? 1 - arm : arm - 1;
            bool to_right = right == (int)lvv_p.full, down = low == (int)lvv_p.full;
            lvv_mark(l, to_right ? cx : cx + 2 - arm, cy, arm, 2);
            lvv_mark(l, cx, down ? cy : cy + 2 - arm, 2, arm);
        }
    }
}

/* With `text` it is a word, without it a sign. Gives back the word, or the button when it has a sign. */
static lv_obj_t *lvv_button(lv_obj_t *parent, int x, int y, int w, int h, const char *text, intptr_t what)
{
    lv_obj_t *b = lvv_box(parent, w, h, 0x282c35);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, what >= LVV_DO_FILM ? 6 : LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0xff8a1f), LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_add_event_cb(b, lvv_touch, LV_EVENT_CLICKED, (void *)what);
    if (!text) {
        lv_obj_add_event_cb(b, lvv_sign, LV_EVENT_DRAW_POST, (void *)what);
        return b;
    }
    lv_obj_t *l = lvv_label(b, text);
    if (l) lv_obj_center(l);
    return l;
}

/* Tells LVGL that nothing under the film can be seen, so it is not painted first. */
static void lvv_covers(lv_event_t *e)
{
    lv_area_t a;
    lv_obj_get_coords((lv_obj_t *)lv_event_get_target(e), &a);
    const lv_area_t *want = lv_event_get_cover_area(e);
    if (lvv_p.front && want->x1 >= a.x1 && want->y1 >= a.y1 && want->x2 <= a.x2 && want->y2 <= a.y2) lv_event_set_cover_res(e, LV_COVER_RES_COVER);
}

static void lvv_paint(lv_event_t *e)
{
    if (!lvv_p.front) return;
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &lvv_p.image;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    a.x2 = a.x1 + (int32_t)lvv_p.image.header.w - 1;
    a.y2 = a.y1 + (int32_t)lvv_p.image.header.h - 1;
    lv_draw_image(lv_event_get_layer(e), &d, &a);
}

static void lvv_gone(lv_event_t *e)
{
    (void)e;
    lvv_p.root = NULL;
    lvv_p.shown_version = 0;
    lvv_player_stop();
}

static void lvv_build(lv_obj_t *panel)
{
    lv_obj_update_layout(panel);
    int w = lv_obj_get_content_width(panel), h = lv_obj_get_content_height(panel);
    if (w < 32 || h < 32) return;
    lvv_p.root = lvv_box(panel, w, h, 0x000000);
    lv_obj_add_flag(lvv_p.root, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_center(lvv_p.root);
    lv_obj_add_flag(lvv_p.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lvv_p.root, lvv_touch, LV_EVENT_CLICKED, (void *)0);
    lv_obj_add_event_cb(lvv_p.root, lvv_gone, LV_EVENT_DELETE, NULL);
    lvv_p.panel_w = (unsigned)w;
    lvv_p.panel_h = (unsigned)h;

    lvv_p.screen = lvv_box(lvv_p.root, 1, 1, 0x000000);
    lv_obj_set_style_bg_opa(lvv_p.screen, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(lvv_p.screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(lvv_p.screen);
    lv_obj_add_event_cb(lvv_p.screen, lvv_paint, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(lvv_p.screen, lvv_covers, LV_EVENT_COVER_CHECK, NULL);

    lvv_p.list = lvv_box(lvv_p.root, w, h, 0x14161b);
    lv_obj_add_flag(lvv_p.list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(lvv_p.list, LV_DIR_VER);

    lvv_p.note = lvv_label(lvv_p.root, "");
    if (lvv_p.note) {
        lv_obj_set_width(lvv_p.note, w - 20);
        lv_obj_set_style_text_align(lvv_p.note, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(lvv_p.note);
    }

    /* Over the film: what is playing at the top, the big buttons in the middle, the line and the rest at the bottom. */
    bool big = w >= 200 && h >= 200;
    int side = big ? 40 : 28, gap = big ? 6 : 3, strip = side + gap * 2, line = big ? 28 : 20;
    lvv_p.top = lvv_box(lvv_p.root, w, strip, 0x14161b);
    lv_obj_set_style_bg_opa(lvv_p.top, LV_OPA_70, 0);
    lvv_button(lvv_p.top, gap, gap, side, side, NULL, LVV_DO_FILMS);
    lvv_p.title = lvv_label(lvv_p.top, "");
#if LV_USE_LABEL
    lv_label_set_long_mode(lvv_p.title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(lvv_p.title, w - side - gap * 4, lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.title, LV_PART_MAIN)));
    lv_obj_align(lvv_p.title, LV_ALIGN_LEFT_MID, side + gap * 3, 0);
#endif

    int most = big ? 68 : 40, small = big ? 50 : 32, apart = w >= 300 ? 34 : big ? 18 : 8;
    lvv_p.middle = lvv_box(lvv_p.root, most + (small + apart) * 2, most, 0x000000);
    lv_obj_set_style_bg_opa(lvv_p.middle, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(lvv_p.middle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(lvv_p.middle, LV_ALIGN_CENTER, 0, (strip - (line + strip)) / 2);
    lvv_button(lvv_p.middle, 0, (most - small) / 2, small, small, "-10", LVV_DO_BACK);
    lvv_p.play_button = lvv_button(lvv_p.middle, small + apart, 0, most, most, NULL, LVV_DO_PAUSE);
    lvv_button(lvv_p.middle, small + apart * 2 + most, (most - small) / 2, small, small, "+10", LVV_DO_ON);

    lvv_p.bar = lvv_box(lvv_p.root, w, line + strip, 0x14161b);
    lv_obj_set_style_bg_opa(lvv_p.bar, LV_OPA_70, 0);
    lv_obj_align(lvv_p.bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    int edge = big ? 14 : 8, thick = big ? 6 : 4, dot = big ? 16 : 10;
    lvv_p.track = lvv_box(lvv_p.bar, w - edge * 2, line, 0x000000); /* tall, so a finger finds it */
    lv_obj_set_style_bg_opa(lvv_p.track, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(lvv_p.track, edge, 0);
    lv_obj_add_flag(lvv_p.track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(lvv_p.track, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_ext_click_area(lvv_p.track, 6);
    lv_obj_add_event_cb(lvv_p.track, lvv_drag, LV_EVENT_ALL, NULL);
    lv_obj_t *groove = lvv_box(lvv_p.track, w - edge * 2, thick, 0x4a5060);
    lvv_p.line = lvv_box(lvv_p.track, 0, thick, 0xff8a1f);
    lvv_p.knob = lvv_box(lvv_p.track, dot, dot, 0xff8a1f);
    lv_obj_t *parts[3] = { groove, lvv_p.line, lvv_p.knob };
    for (int i = 0; i < 3; i++) {
        lv_obj_remove_flag(parts[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(parts[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_align(parts[i], LV_ALIGN_LEFT_MID, i == 2 ? -dot / 2 : 0, 0);
    }
    lvv_button(lvv_p.bar, gap, line + gap, side, side, NULL, LVV_DO_QUIETER);
    int loud = w >= 300 ? 34 : 0; /* on a wide panel, how loud it is stands between the two */
    lvv_button(lvv_p.bar, gap * 2 + side + loud, line + gap, side, side, NULL, LVV_DO_LOUDER);
    lvv_p.loud = loud ? lvv_label(lvv_p.bar, "") : NULL;
    lvv_p.full_button = lvv_button(lvv_p.bar, w - gap - side, line + gap, side, side, NULL, LVV_DO_FULL);
    lvv_p.time = lvv_label(lvv_p.bar, "");
#if LV_USE_LABEL
    if (lvv_p.loud) {
        lv_obj_set_width(lvv_p.loud, loud + gap);
        lv_obj_set_style_text_align(lvv_p.loud, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(lvv_p.loud, LV_ALIGN_BOTTOM_LEFT, gap + side, -(strip - lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.loud, LV_PART_MAIN))) / 2);
    }
    int left = gap * 3 + side * 2 + loud, wide = w - gap * 2 - side - left;
    lv_obj_set_width(lvv_p.time, wide);
    lv_obj_set_style_text_align(lvv_p.time, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lvv_p.time, LV_ALIGN_BOTTOM_LEFT, left, -(strip - lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.time, LV_PART_MAIN))) / 2);
#endif
    lvv_p.held_ms = -1;
    lvv_buttons(false);
}

static void lvv_show_list(void)
{
    lvv_p.shown_version = lvv_p.films_version;
    lv_obj_clean(lvv_p.list);
    int w = lv_obj_get_width(lvv_p.list), row = 44;
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    for (uint32_t i = 0; i < lvv_p.film_count; i++) {
        lv_obj_t *l = lvv_button(lvv_p.list, 6, 6 + (int)i * (row + 6), w - 12, row, lvv_p.films[i].name, LVV_DO_FILM + (intptr_t)i);
#if LV_USE_LABEL
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_size(l, w - 28, lv_font_get_line_height(lv_obj_get_style_text_font(l, LV_PART_MAIN)));
#else
        (void)l;
#endif
    }
    xSemaphoreGive(lvv_p.lock);
}

static void lvv_no_front(void)
{
    free(lvv_p.front);
    free(lvv_p.room);
    lvv_p.front = NULL;
    lvv_p.room = NULL;
    lvv_p.front_size = 0;
}

/* Works out how big the film is drawn, and gets the memory for it. */
static void lvv_size_up(const lvv_t *f)
{
    lvv_p.film_w = f->w;
    lvv_p.film_h = f->h;
    lvv_p.fit_full = lvv_p.full;
    lvv_p.fit = lvv_fit(f->w, f->h, (int)lvv_p.panel_w, (int)lvv_p.panel_h, lvv_p.fit_full);
    size_t panel = (size_t)lvv_p.panel_w * lvv_p.panel_h * 2, film = (size_t)f->w * f->h * 2;
    if (lvv_p.front_size != panel) {
        lvv_no_front();
        lvv_p.room = (uint32_t *)heap_caps_malloc_prefer(lvv_p.panel_w * 8, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        lvv_p.front = lvv_p.room ? (uint16_t *)lvv_big(panel) : NULL;
        if (lvv_p.front) lvv_p.front_size = panel;
        else { /* a big panel and little memory: its own size will have to do */
            lvv_p.front = (uint16_t *)lvv_big(film);
            lvv_p.front_size = lvv_p.front ? film : 0;
            lvv_p.fit = lvv_fit(f->w, f->h, f->w, f->h, false);
        }
    }
    lvv_p.no_room = !lvv_p.front;
    memset(&lvv_p.image, 0, sizeof(lvv_p.image));
    lvv_p.image.header.magic = LV_IMAGE_HEADER_MAGIC;
    lvv_p.image.header.cf = LV_COLOR_FORMAT_RGB565;
    lvv_p.image.header.w = (uint32_t)lvv_p.fit.w;
    lvv_p.image.header.h = (uint32_t)lvv_p.fit.h;
    lvv_p.image.header.stride = (uint32_t)lvv_p.fit.w * 2;
    lvv_p.image.data = (const uint8_t *)lvv_p.front;
    lvv_p.image.data_size = (uint32_t)lvv_p.fit.w * (uint32_t)lvv_p.fit.h * 2;
    lv_obj_set_size(lvv_p.screen, lvv_p.fit.w, lvv_p.fit.h);
    lv_obj_center(lvv_p.screen);
    lv_obj_update_layout(lvv_p.screen);
    lv_obj_invalidate(lvv_p.root);
}

/* Copies what changed from the player's picture to the one LVGL draws, enlarged to fit the panel. */
static void lvv_take_picture(void)
{
    if (!lvv_swap(&lvv_p.picture, 1, 2)) return;
    int64_t begun_at = esp_timer_get_time();
    lvv_t *f = lvv_p.f;
    if (!lvv_p.front || f->w != lvv_p.film_w || f->h != lvv_p.film_h || lvv_p.full != lvv_p.fit_full) {
        lvv_size_up(f);
        for (int row = 0; row < f->h / 16; row++) lvv_p.x1[row] = 0, lvv_p.x2[row] = f->w;
    }
    lv_area_t all, a, sum = { 0, 0, -1, -1 };
    lv_obj_get_coords(lvv_p.screen, &all);
    for (int row = 0; lvv_p.front && row < f->h / 16; row++) {
        int part[4] = { lvv_p.x1[row], row * 16, lvv_p.x2[row], row * 16 + 16 };
        if (part[0] >= part[2]) continue;
        lvv_enlarge(f->pixels, f->w, f->h, lvv_p.front, &lvv_p.fit, part, lvv_p.room);
        lvv_p.x1[row] = 0xffff;
        lvv_p.x2[row] = 0;
        if (part[0] >= part[2] || part[1] >= part[3]) continue; /* in the part that is cut off */
        a.x1 = all.x1 + part[0];
        a.x2 = all.x1 + part[2] - 1;
        a.y1 = all.y1 + part[1];
        a.y2 = all.y1 + part[3] - 1;
        /* For every piece LVGL goes through all it has on the screen, which costs as much as thousands of pixels. So rows are put together. */
        lv_area_t both = { LV_MIN(a.x1, sum.x1), LV_MIN(a.y1, sum.y1), LV_MAX(a.x2, sum.x2), LV_MAX(a.y2, sum.y2) };
        if (sum.x2 < 0) sum = a;
        else if (lv_area_get_size(&both) < lv_area_get_size(&sum) + lv_area_get_size(&a) + LVV_WASTE) sum = both;
        else {
            lv_obj_invalidate_area(lvv_p.screen, &sum);
            sum = a;
        }
    }
    if (sum.x2 >= 0) lv_obj_invalidate_area(lvv_p.screen, &sum);
    lvv_p.copy_us += (uint32_t)(esp_timer_get_time() - begun_at);
    __atomic_store_n(&lvv_p.picture, 0, __ATOMIC_RELEASE);
}

static bool lvv_begin(const lvv_player_setup_t *setup)
{
    static bool tried;
    if (tried) return lvv_p.play != NULL;
    tried = true;
    lvv_p.setup = *setup;
    lvv_p.sock = lvv_p.file = -1;
    lvv_p.volume = 60;
    lvv_p.cards = (lvv_card_t *)lvv_big(sizeof(lvv_card_t) * LVV_FILMS);
    lvv_p.films = (lvv_film_t *)lvv_big(sizeof(lvv_film_t) * LVV_FILMS);
    lvv_p.incoming = (lvv_film_t *)lvv_big(sizeof(lvv_film_t) * LVV_FILMS);
    if (!lvv_p.films || !lvv_p.incoming || !lvv_p.cards) {
        LV_LOG_WARN("lvv: films need a board with PSRAM, turned on in its settings");
        return false;
    }
    memset(lvv_p.films, 0, sizeof(lvv_film_t) * LVV_FILMS);
    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(lvv_p.id, sizeof(lvv_p.id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    lvv_p.lock = xSemaphoreCreateMutex();
    lvv_p.orders = xQueueCreate(8, sizeof(lvv_order_t));
    /* On the Wi-Fi core, so LVGL keeps the other one to itself. */
    TaskHandle_t play = NULL;
    if (!lvv_p.lock || !lvv_p.orders || xTaskCreatePinnedToCore(lvv_play_task, "lvv_play", 4096, NULL, 2, &play, 0) != pdPASS) return false;
    lvv_p.play = play;
    xTaskCreatePinnedToCore(lvv_sound_task, "lvv_sound", 3072, NULL, 6, NULL, 0);
    xTaskCreatePinnedToCore(lvv_net_task, "lvv_net", 7168, NULL, 3, NULL, 0);
    return true;
}

void lvv_player_run(lv_obj_t *panel, const lvv_player_setup_t *setup)
{
    /* The card was pulled out. LCD Wizard is about to let go of it, so ours must be closed first. */
    if (card_going && card_going() && !lvv_p.card_out) {
        lvv_p.card_out = true;
        for (int i = 0; i < 300 && (lvv_p.card_busy || lvv_p.card_listing || lvv_p.file > 0); i++) vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
    if (!panel) return;
    bool works = lvv_begin(setup);
    if (!lvv_p.root) lvv_build(panel);
    if (!lvv_p.root) return;
    if (!works) {
        lvv_text(lvv_p.note, "Films need a board with PSRAM. Turn PSRAM on in the board settings.");
        return;
    }
    if (lvv_p.active && !lvv_p.paused && lv_obj_get_screen(lvv_p.root) != lv_screen_active()) lvv_p.paused = true;
    /* Music that is started during a film takes the sound chip, so the film makes way. */
    if (lvv_p.sound_open && !lvv_p.quit && audio_is_playing && audio_is_playing()) lvv_player_stop();
    lvv_take_picture();

    static uint32_t last;
    if (lv_tick_elaps(last) < 200) return;
    last = lv_tick_get();
    bool film = lvv_p.active;
    if (!film && lvv_p.front) {
        lvv_no_front();
        lv_obj_invalidate(lvv_p.screen);
    }
    if (!film && lvv_p.shown_version != lvv_p.films_version) lvv_show_list();
    int status = lvv_p.status;
    bool list = !film && lvv_p.film_count && status < LVV_NO_MEMORY;
    lvv_hide(lvv_p.list, film || !list);
    static char shown[16];
    static bool was_paused;
    if (film && strcmp(shown, lvv_p.film) != 0) { /* a film has just begun: show that there are buttons */
        strncpy(shown, lvv_p.film, sizeof(shown) - 1);
        xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
        for (uint32_t i = 0; i < lvv_p.film_count; i++) if (strcmp(lvv_p.films[i].id, shown) == 0) lvv_text(lvv_p.title, lvv_p.films[i].name);
        xSemaphoreGive(lvv_p.lock);
        lvv_p.held_ms = -1;
        lvv_buttons(true);
        lvv_p.touched = lv_tick_get();
    }
    if (!film) shown[0] = 0;
    else if (lvv_p.waiting || !lvv_p.playing) lvv_p.touched = lv_tick_get(); /* the time to read them starts with the picture */
    if (!film || (!lvv_p.paused && lv_tick_elaps(lvv_p.touched) > 4000)) lvv_buttons(false);
    if (was_paused != lvv_p.paused) {
        was_paused = lvv_p.paused;
        lv_obj_invalidate(lvv_p.play_button);
    }
    const char *note = film ? (lvv_p.waiting || !lvv_p.playing ? "Loading" : "")
        : list ? ""
        : status == LVV_NO_WIFI ? "Waiting for Wi-Fi, or an SD card with films"
        : status == LVV_LOOKING ? "Looking for ESP32_Media_Encoder on your computer"
        : status == LVV_BAD_CODE ? "This board is not known. Export my_animations.cpp again."
        : status == LVV_NO_MEMORY ? "Not enough memory for that film"
        : status == LVV_NO_FILM ? "That film is not answering"
        : status == LVV_CARD_GONE ? "The SD card was taken out"
        : status == LVV_BAD_FILM ? "That film on the SD card is damaged. Copy it again."
        : lvv_p.films_version ? "No films for this size of panel yet" : "Loading";
    lvv_text(lvv_p.note, note);
    if (film && !lv_obj_has_flag(lvv_p.bar, LV_OBJ_FLAG_HIDDEN)) {
        if (lvv_p.held && lv_tick_elaps(lvv_p.held) > 1000) lvv_p.held = 0, lvv_p.held_ms = -1; /* the film has got there by now */
        uint32_t ms = lvv_p.held_ms >= 0 ? (uint32_t)lvv_p.held_ms : lvv_p.now_ms, s = ms / 1000, all = lvv_p.length_ms / 1000;
        char t[48];
        if (all) snprintf(t, sizeof(t), "%lu:%02lu / %lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60), (unsigned long)(all / 60), (unsigned long)(all % 60));
        else snprintf(t, sizeof(t), "Live");
        lvv_text(lvv_p.time, t);
        snprintf(t, sizeof(t), "%ld", (long)lvv_p.volume);
        lvv_text(lvv_p.loud, t);
        int32_t x = lvv_p.length_ms ? (int32_t)((uint64_t)lv_obj_get_width(lvv_p.track) * (ms < lvv_p.length_ms ? ms : lvv_p.length_ms) / lvv_p.length_ms) : 0;
        lv_obj_set_width(lvv_p.line, x);
        lv_obj_align(lvv_p.knob, LV_ALIGN_LEFT_MID, x - lv_obj_get_width(lvv_p.knob) / 2, 0);
        lvv_hide(lvv_p.knob, !lvv_p.length_ms);
    }
}

#else /* not an ESP32: nothing to play on */

void lvv_player_run(lv_obj_t *panel, const lvv_player_setup_t *setup) { (void)panel; (void)setup; }
void lvv_player_play(const char *id, uint32_t ms) { (void)id; (void)ms; }
void lvv_player_pause(bool pause) { (void)pause; }
void lvv_player_skip(int seconds) { (void)seconds; }
void lvv_player_volume(int percent) { (void)percent; }
void lvv_player_stop(void) {}
void lvv_player_full(bool full) { (void)full; }

#endif

/* bee50: 5847 bytes */
static const uint8_t lva_bee50[5847] = {
76,86,65,49,2,32,50,0,50,0,37,0,83,0,32,0,16,0,0,1,215,22,0,0,
0,0,0,0,196,27,230,150,0,0,0,0,151,125,138,26,145,119,131,62,133,106,125,103,
120,80,100,158,96,58,76,255,124,46,89,255,128,79,104,202,229,209,152,105,138,160,201,136,
108,79,95,254,154,64,112,249,85,92,125,255,119,77,137,254,122,104,114,254,219,198,150,154,
72,123,172,254,131,161,209,192,170,130,100,255,153,135,145,245,57,156,208,255,81,141,218,255,
241,217,147,190,114,136,229,254,97,158,240,255,105,175,207,253,77,185,239,255,166,183,169,255,
227,195,139,244,98,212,249,255,253,208,139,255,254,230,151,255,208,143,150,222,94,21,112,230,
255,15,149,90,253,133,249,108,87,144,123,137,233,14,195,148,110,139,29,57,0,21,97,127,
166,138,196,148,107,100,114,192,99,202,51,8,123,195,252,196,106,216,209,203,191,33,89,201,
149,204,77,142,88,65,35,145,112,132,88,116,6,93,190,135,32,129,218,123,172,72,227,137,
237,141,196,180,216,91,220,207,231,25,45,203,13,95,156,202,151,148,64,157,10,143,120,74,
12,251,231,24,85,166,56,218,83,170,117,142,85,129,9,28,218,24,237,35,30,112,185,9,
12,133,51,4,126,159,68,115,205,54,219,23,115,177,52,142,174,40,86,147,92,12,154,62,
81,175,125,177,109,33,29,227,129,243,218,132,179,46,226,61,148,152,85,112,24,75,10,48,
122,95,213,209,209,157,222,223,174,184,181,243,182,111,252,143,4,224,22,181,243,26,236,84,
32,79,193,45,223,79,113,222,165,239,203,66,183,69,12,235,221,198,70,74,88,49,106,32,
254,233,122,143,126,100,211,144,61,4,204,171,101,187,6,225,205,90,5,52,175,134,98,103,
189,126,156,97,121,67,164,163,78,92,63,147,210,122,68,92,245,202,54,135,198,134,96,39,
153,41,14,84,154,44,100,134,135,215,152,90,211,223,207,138,73,103,96,150,63,138,198,38,
60,60,218,2,123,162,114,98,106,48,87,8,218,242,118,83,112,24,218,99,120,16,141,11,
70,161,199,18,5,44,200,166,143,50,198,44,15,108,154,40,223,174,124,153,221,233,70,22,
233,168,233,97,2,104,13,178,250,21,57,174,250,252,173,74,116,185,218,69,90,65,184,86,
98,251,246,224,243,27,59,166,158,100,165,213,64,178,2,67,23,83,146,54,223,26,50,51,
179,68,11,196,221,189,113,219,5,0,169,38,177,166,160,149,49,147,212,63,72,132,219,48,
29,247,163,105,45,147,250,156,211,182,16,133,114,139,188,61,251,244,192,100,170,59,3,168,
3,6,40,184,236,195,102,242,206,156,47,216,18,155,100,115,195,73,208,84,193,92,99,161,
168,57,191,12,128,20,188,35,215,190,37,142,182,48,107,211,199,143,74,131,110,103,113,220,
121,35,107,189,157,83,132,220,160,118,9,162,40,117,62,174,67,22,105,240,128,236,67,13,
43,151,67,224,204,107,33,38,71,60,129,254,127,31,145,149,2,114,190,11,149,15,68,200,
148,128,43,254,242,81,131,242,218,198,224,94,157,225,186,147,83,237,117,254,69,25,80,12,
43,62,90,119,247,153,33,122,75,43,251,158,231,160,75,122,178,197,145,45,217,9,80,131,
51,112,122,234,58,183,217,95,237,206,209,127,251,61,81,237,149,40,101,73,133,217,197,65,
75,213,29,123,164,167,0,241,36,50,2,37,143,78,244,147,246,224,138,188,186,231,19,117,
179,49,90,221,230,66,137,215,130,10,29,155,132,10,146,135,200,69,228,175,246,8,118,30,
201,1,214,109,139,226,204,70,17,175,144,79,237,43,69,216,211,186,48,31,216,115,229,173,
96,65,235,125,24,229,3,62,221,231,113,111,30,47,115,32,242,187,58,250,146,108,185,34,
176,65,211,8,0,249,92,106,19,144,71,26,183,62,178,155,163,232,245,11,158,62,95,109,
140,58,53,138,163,217,20,236,154,190,80,38,2,51,157,195,251,243,60,210,22,195,158,207,
195,221,37,106,113,187,116,99,101,194,154,110,161,105,21,211,22,145,190,242,129,186,146,54,
132,161,211,149,216,188,131,99,43,237,21,195,1,151,228,178,57,196,109,235,185,90,184,27,
206,221,76,125,70,114,19,138,36,184,118,148,31,202,54,243,144,154,97,61,176,141,202,141,
103,199,199,77,248,147,43,30,151,118,22,118,58,114,145,13,228,217,16,167,136,76,131,229,
163,142,46,84,104,64,143,118,63,163,178,90,97,138,226,92,105,215,38,75,53,111,192,63,
241,209,27,45,237,195,73,31,45,150,175,65,49,230,151,104,184,217,150,56,110,225,254,12,
132,219,241,153,85,218,14,10,182,206,243,172,33,224,35,180,162,38,30,222,200,204,22,234,
147,98,208,87,120,214,130,11,180,160,112,42,249,148,113,230,42,92,116,181,195,196,44,244,
150,197,38,122,254,16,109,62,123,50,86,191,116,49,24,210,110,169,66,34,53,77,73,177,
171,59,32,237,206,207,120,209,14,125,223,92,225,57,16,94,142,154,178,128,212,239,18,100,
97,161,4,146,131,228,197,27,73,173,184,171,176,5,240,133,81,231,60,205,203,21,48,181,
49,254,78,95,121,15,130,10,89,98,205,120,107,160,109,11,222,188,231,162,180,178,227,17,
35,34,87,187,78,184,191,209,178,92,95,6,57,125,35,110,183,240,132,175,130,97,142,242,
106,109,38,226,72,70,69,118,217,40,243,243,193,194,90,201,2,154,230,117,90,129,231,27,
189,52,159,41,18,16,204,112,40,45,244,106,67,9,60,246,239,192,130,224,12,167,182,34,
223,138,78,28,236,114,170,3,218,37,81,185,24,201,151,243,51,50,125,151,237,178,6,242,
205,246,232,61,24,5,131,57,138,205,39,52,66,27,27,109,157,195,12,243,243,74,134,188,
45,160,182,75,126,33,43,49,27,78,214,92,222,112,233,55,151,12,157,153,117,2,99,68,
93,40,213,21,225,179,91,190,118,185,231,45,24,196,33,31,20,131,149,112,8,249,112,219,
48,236,202,181,239,246,219,14,246,174,64,22,230,142,35,131,38,151,173,177,114,163,166,86,
57,245,35,64,117,86,26,91,57,145,138,83,13,207,195,137,139,19,236,17,248,255,125,163,
109,176,59,84,137,139,43,153,108,96,93,163,94,254,155,169,59,43,20,171,200,79,25,11,
170,74,48,136,46,7,178,181,71,4,10,228,185,180,244,16,176,231,205,85,224,187,2,120,
222,19,164,198,178,162,200,193,123,255,250,221,70,79,109,183,138,24,181,191,3,133,48,224,
69,239,185,135,172,191,224,78,223,26,142,31,107,187,52,200,136,85,113,207,191,213,142,134,
173,43,54,15,49,231,63,98,25,4,189,158,214,186,107,230,34,95,211,26,225,64,214,40,
128,203,77,187,59,210,148,255,79,159,254,50,118,5,195,107,30,18,157,82,104,222,111,146,
88,85,105,71,72,107,92,150,50,216,74,164,254,131,126,116,171,87,186,154,209,193,144,197,
75,102,157,108,131,239,35,203,136,142,109,138,2,165,7,144,176,240,231,108,191,228,8,104,
70,212,249,109,38,162,218,129,55,99,172,62,215,235,218,92,64,186,231,29,8,84,3,195,
246,208,230,56,33,112,164,97,135,76,34,199,186,162,224,45,65,24,109,250,145,229,242,57,
12,76,160,182,136,219,47,48,231,91,115,10,30,227,171,44,14,140,231,42,31,227,132,129,
57,75,169,14,197,37,3,40,88,192,139,157,166,234,47,10,64,234,93,248,188,120,100,139,
57,157,202,197,79,198,124,84,190,90,216,140,155,80,117,135,114,250,150,196,68,126,76,99,
211,81,39,66,197,242,73,69,198,170,39,226,200,54,125,219,161,67,167,68,83,173,80,182,
192,21,89,63,24,181,61,145,4,105,27,125,148,193,153,5,45,62,113,107,74,173,65,96,
128,110,151,97,56,105,251,234,190,197,111,239,119,89,238,144,116,254,253,12,173,100,205,216,
154,221,194,74,81,99,10,145,121,150,246,178,171,173,31,194,213,26,225,39,246,214,158,131,
247,201,48,230,3,199,12,202,2,234,205,190,175,82,1,133,251,4,213,178,83,0,188,88,
14,110,42,198,99,183,193,206,198,13,113,66,19,1,98,13,112,17,247,127,182,69,176,171,
202,242,80,95,85,210,178,221,59,210,102,78,44,9,203,57,100,46,178,206,66,186,102,143,
241,196,195,162,96,208,230,135,145,125,122,165,84,216,53,86,108,243,230,178,203,127,110,18,
200,130,119,190,0,134,126,172,92,255,71,111,190,45,131,110,211,165,222,150,64,26,160,102,
70,249,32,217,136,91,175,214,167,240,0,219,190,133,183,191,183,152,25,80,89,255,16,90,
102,155,209,105,63,82,220,171,98,140,89,92,234,186,47,104,237,52,197,100,33,235,25,156,
237,141,245,175,158,1,22,171,49,186,52,210,220,85,145,195,65,148,224,119,137,130,38,196,
109,48,148,10,44,28,35,20,46,154,36,140,6,247,61,68,48,152,150,40,25,186,219,92,
182,250,90,15,141,206,9,150,112,26,84,145,74,70,55,249,20,171,173,133,198,56,75,184,
24,179,143,125,246,195,152,20,196,65,31,235,170,254,38,217,51,150,234,235,105,37,132,233,
95,36,126,100,90,91,38,234,190,35,154,32,111,220,142,105,111,89,4,161,173,54,67,35,
41,139,60,78,41,176,197,113,87,212,6,129,204,168,34,181,98,44,148,36,247,232,159,187,
107,101,88,71,128,148,104,241,177,139,169,106,148,176,6,223,204,123,208,182,123,96,128,91,
47,190,123,7,122,155,213,145,204,229,197,44,77,182,39,142,141,12,105,213,86,18,13,52,
213,126,225,181,84,8,248,210,95,177,119,147,148,117,200,53,28,204,22,233,28,16,32,81,
185,5,131,229,210,165,47,236,150,132,36,30,30,236,187,132,50,180,128,219,68,212,11,184,
157,214,60,231,43,204,39,41,221,225,177,104,1,129,167,39,96,115,139,190,33,228,157,75,
58,244,51,115,46,104,101,28,237,116,200,141,170,174,3,89,34,225,129,13,236,0,103,98,
47,110,123,62,102,163,140,77,246,110,75,227,35,68,93,248,121,90,20,60,101,165,51,210,
190,171,254,205,251,118,132,157,81,183,195,25,199,46,179,7,200,141,16,9,138,104,60,110,
173,111,105,150,15,204,112,67,184,42,21,87,23,221,181,163,14,128,241,136,216,217,104,64,
31,192,227,187,21,159,69,239,11,61,236,232,50,244,219,202,219,111,220,186,3,215,217,104,
185,157,150,26,132,252,231,209,26,147,149,66,130,12,49,242,174,251,231,196,163,188,243,116,
186,36,9,121,236,148,144,232,229,4,134,150,228,9,110,238,0,16,27,11,166,93,111,38,
18,253,85,123,93,90,242,180,152,166,21,153,194,201,217,155,143,196,99,82,12,154,240,205,
65,181,69,108,84,195,161,100,192,217,160,201,188,3,232,56,140,230,252,26,68,190,194,79,
126,74,168,213,37,213,208,191,222,110,8,48,250,234,179,24,192,171,191,12,199,65,190,234,
113,127,207,132,251,114,138,82,87,24,58,212,50,68,48,124,190,132,206,217,70,194,66,148,
155,65,206,214,73,40,205,122,148,30,168,198,251,203,228,237,248,24,34,39,81,59,145,33,
230,140,22,40,218,27,47,157,24,103,210,179,194,255,122,155,178,253,20,251,221,222,123,98,
68,246,187,18,115,208,176,86,234,120,61,1,119,71,174,59,173,50,3,150,91,179,217,47,
36,55,111,99,104,159,38,177,212,48,118,120,7,232,48,213,90,49,228,5,196,142,158,121,
202,63,68,137,90,111,84,62,17,161,118,61,104,92,203,93,180,152,47,208,110,25,191,241,
230,126,22,117,93,94,12,80,91,39,58,112,4,89,187,220,217,235,119,242,183,184,135,195,
177,123,90,48,207,144,233,43,159,102,127,42,237,193,64,121,127,99,23,8,41,67,255,71,
43,122,229,80,181,135,200,224,201,141,199,180,61,130,252,44,245,80,70,219,125,23,173,124,
223,129,20,135,80,78,151,215,232,250,76,32,186,147,32,26,151,214,31,235,86,239,119,38,
158,224,38,227,52,225,40,58,104,149,243,117,23,82,242,59,204,12,126,132,48,184,97,198,
227,48,216,159,99,2,33,57,146,101,144,56,161,14,28,60,87,142,196,148,170,182,117,19,
203,171,61,241,155,205,91,235,228,115,196,39,30,14,63,99,0,23,36,168,91,170,20,93,
97,48,105,145,53,114,209,224,16,214,42,140,232,189,99,156,177,129,66,243,2,227,6,159,
231,80,114,16,198,94,132,100,174,47,217,150,22,181,157,101,205,190,102,35,4,192,38,208,
71,227,218,249,151,208,16,6,64,101,102,31,12,173,209,108,7,35,112,73,146,43,34,33,
187,4,160,56,204,22,245,46,229,103,14,158,245,97,194,202,46,125,22,32,207,199,0,27,
112,147,184,41,116,75,99,252,59,229,166,219,25,174,192,27,49,23,30,89,125,9,39,25,
245,163,139,94,209,202,242,34,7,126,1,208,119,21,77,87,235,128,24,12,240,142,99,148,
68,248,140,81,165,251,107,49,144,194,107,125,245,230,184,89,172,43,7,124,150,126,211,115,
137,60,192,227,47,39,241,14,245,112,87,1,160,160,132,21,41,215,243,127,152,220,144,19,
15,0,200,1,211,173,54,194,19,18,59,252,123,174,119,101,57,19,239,73,104,56,177,131,
108,59,76,31,237,222,140,139,104,217,184,214,198,192,59,107,236,52,118,97,27,71,147,36,
152,50,214,101,216,220,15,67,112,77,17,176,225,57,20,172,176,223,22,219,149,62,244,163,
180,103,11,76,60,0,241,198,210,178,146,122,179,214,144,46,229,210,128,67,43,186,112,230,
18,114,142,60,19,89,186,165,220,154,246,86,193,43,140,34,67,178,185,57,182,155,132,8,
202,87,108,248,43,39,172,238,87,232,226,85,127,117,241,141,148,153,13,18,197,136,136,240,
14,117,2,199,65,138,16,226,56,199,129,114,166,128,157,112,65,55,118,34,232,6,53,243,
80,161,20,248,39,208,27,146,155,9,24,193,200,54,26,14,213,194,70,33,136,101,173,220,
128,107,23,121,115,232,113,230,7,109,234,99,138,73,226,62,180,228,251,139,108,75,249,224,
53,172,140,142,57,251,1,228,54,112,255,226,170,59,142,156,120,39,31,4,209,97,35,117,
7,61,243,101,97,160,166,58,197,175,136,192,45,77,3,241,65,235,147,131,212,165,219,227,
254,20,65,253,42,107,233,198,206,11,176,17,102,135,153,21,47,174,119,35,210,53,88,2,
111,65,181,199,230,22,198,201,137,13,173,134,22,135,191,4,125,144,169,152,12,206,193,86,
32,19,87,13,166,246,230,200,68,127,86,20,12,149,184,36,197,189,47,3,65,147,120,92,
244,228,80,5,179,132,127,18,68,46,127,31,24,210,153,63,125,191,160,227,189,27,124,192,
223,211,218,248,197,136,59,128,125,22,32,214,188,35,140,71,98,55,71,253,172,158,34,165,
233,157,73,130,153,200,101,242,203,24,77,175,101,101,141,175,54,112,57,73,48,2,54,133,
88,1,211,193,184,39,213,153,104,177,252,84,199,59,80,105,157,116,155,66,100,212,168,190,
77,220,21,73,88,21,55,8,161,222,59,16,40,226,196,48,248,211,86,102,84,236,87,79,
166,220,1,233,19,76,5,106,230,122,10,7,145,103,254,38,227,128,42,118,244,63,182,173,
203,45,212,56,32,31,140,42,244,86,194,43,9,71,100,121,160,236,177,2,139,117,26,237,
199,148,184,144,99,222,56,172,27,155,86,230,11,237,234,117,94,221,235,85,79,44,181,115,
118,55,225,151,234,91,231,147,130,5,136,212,143,37,255,85,207,168,144,23,161,13,94,117,
98,229,57,83,70,44,70,85,211,52,227,174,82,48,202,217,164,52,64,76,226,207,76,22,
154,113,211,203,161,98,103,37,3,222,129,95,194,224,169,60,172,186,247,105,105,2,120,166,
216,217,125,2,1,240,182,34,219,233,122,16,34,57,167,213,84,20,17,122,148,236,195,78,
94,42,93,91,7,24,38,251,226,159,34,151,24,29,216,215,141,69,220,225,108,45,219,234,
102,41,148,57,222,92,124,6,152,79,113,8,146,134,131,197,131,55,13,169,63,104,115,71,
0,106,71,33,14,214,30,164,66,158,27,253,174,9,191,215,18,124,185,188,176,37,133,18,
36,171,255,110,162,24,79,210,147,188,143,191,203,155,119,132,136,144,239,199,172,124,87,140,
148,129,93,239,48,55,48,187,142,216,201,185,96,88,73,87,11,135,127,170,47,113,136,185,
174,192,239,99,166,143,183,168,112,199,201,149,57,100,17,154,50,127,205,35,119,80,207,34,
155,198,168,100,204,38,246,108,121,120,214,160,54,171,240,92,122,29,50,163,215,221,107,155,
233,200,69,231,37,186,223,14,73,255,91,51,21,60,58,19,255,130,93,99,223,113,196,70,
242,194,200,220,103,255,85,138,150,29,150,55,64,8,12,143,86,88,77,57,115,221,16,56,
30,235,75,157,53,242,191,3,176,169,154,193,31,187,79,42,158,220,27,240,189,226,22,220,
0,205,50,179,244,233,164,142,22,66,65,245,30,205,11,85,176,120,11,79,111,150,240,216,
120,194,110,72,207,18,101,144,19,205,202,51,194,65,35,192,246,238,64,0,243,137,114,185,
189,9,11,236,251,111,77,93,183,143,225,190,43,112,198,217,13,57,233,217,67,67,130,243,
102,78,46,254,58,41,30,43,14,45,197,3,155,145,247,204,181,34,54,249,103,219,224,200,
29,226,64,157,34,190,14,216,46,106,185,86,191,107,185,251,187,25,14,165,54,1,49,194,
35,22,89,133,7,121,183,90,188,101,3,77,90,14,133,97,122,15,128,50,51,228,230,191,
216,55,122,25,73,66,254,140,213,87,166,80,244,169,158,105,85,86,229,233,41,119,215,206,
194,18,111,159,167,54,156,9,184,33,98,133,147,213,96,103,255,149,196,5,232,245,84,14,
32,33,15,236,145,253,50,158,90,123,114,180,13,87,176,190,150,142,164,26,247,2,69,119,
90,24,169,112,173,185,43,72,190,249,224,168,234,76,109,46,65,148,111,99,204,148,244,255,
42,206,147,61,177,13,66,106,243,37,40,83,251,65,168,20,172,55,18,108,52,240,50,170,
110,226,77,54,172,194,255,239,212,152,108,214,253,155,91,223,242,238,85,102,190,168,51,183,
238,205,233,193,142,102,207,198,175,109,53,39,65,113,104,195,14,107,57,187,127,86,114,188,
60,6,76,21,158,119,12,156,41,211,39,199,166,198,104,68,18,162,155,216,115,180,18,216,
233,160,74,137,52,134,151,117,144,112,173,87,162,133,245,127,28,142,114,168,159,220,130,225,
244,63,232,123,188,16,97,38,67,42,251,28,214,164,134,146,162,3,84,207,38,234,237,236,
76,170,225,11,237,79,59,81,155,183,64,0,83,25,214,163,6,63,168,221,189,28,55,21,
140,120,85,195,242,104,125,221,52,124,192,198,133,248,100,96,131,23,89,45,29,220,231,170,
114,173,137,36,242,207,76,30,109,213,238,164,91,130,202,38,84,192,26,28,94,153,115,56,
132,158,154,94,20,220,159,116,202,73,127,51,89,209,173,202,233,132,58,2,51,60,188,151,
168,19,253,254,149,225,125,248,99,39,41,244,179,154,86,151,52,110,205,62,136,214,6,104,
31,208,132,79,224,248,227,3,140,16,68,137,220,26,40,50,202,148,232,57,111,185,70,159,
50,224,245,177,97,65,81,213,58,75,116,67,208,195,104,142,207,169,16,95,51,207,202,197,
198,49,8,52,155,148,85,189,8,193,67,75,238,82,188,195,146,11,238,35,121,150,35,30,
196,162,132,230,20,244,3,167,54,95,132,49,141,28,241,223,41,96,168,23,6,131,128,21,
128,182,73,183,114,158,57,197,48,82,19,140,130,155,174,115,170,150,110,1,88,208,38,150,
149,207,53,83,61,41,87,52,174,103,166,189,53,21,163,72,198,157,107,197,23,30,224,99,
202,252,49,204,65,190,216,14,30,142,170,223,199,133,155,172,89,146,9,243,19,182,235,160,
240,152,12,91,251,230,212,181,239,131,9,124,244,161,192,222,25,112,241,74,31,130,129,63,
29,117,115,9,69,108,72,219,117,237,4,250,233,159,144,52,97,105,58,204,225,26,238,110,
214,34,152,170,253,91,124,206,100,150,211,125,159,41,89,39,20,185,243,121,221,116,241,199,
43,196,126,144,57,74,202,138,244,170,122,110,39,66,4,110,145,210,72,64,236,89,44,92,
196,59,77,64,189,56,226,55,179,29,29,50,134,180,3,223,62,9,158,223,115,231,227,131,
25,107,189,52,27,131,125,203,21,242,38,13,55,242,3,81,163,248,74,226,105,20,19,142,
140,106,140,231,21,88,116,157,174,158,180,104,14,56,46,155,132,113,70,105,110,242,36,17,
127,114,124,49,98,97,17,85,105,70,122,200,234,54,219,103,59,164,194,203,190,233,141,70,
102,227,247,142,62,26,159,163,218,121,204,13,233,254,240,121,165,143,88,152,33,179,57,90,
250,72,58,74,204,242,194,23,12,73,248,92,28,141,206,189,8,199,125,134,117,185,158,119,
241,134,2,235,243,33,122,103,146,48,77,107,116,45,238,246,236,44,1,179,232,8,199,21,
227,58,228,234,235,207,78,32,83,66,151,7,5,40,36,74,54,25,239,78,91,9,87,34,
81,28,37,73,207,69,73,85,119,250,231,205,193,89,159,81,21,60,230,182,230,212,156,84,
135,178,127,51,34,203,37,201,241,47,216,49,114,237,254,44,37,20,13,198,208,180,106,28,
188,10,106,151,214,164,93,235,113,242,170,154,124,221,178,119,55,112,186,113,166,155,109,76,
157,152,41,189,28,181,43,133,132,200,98,234,141,183,106,27,77,94,89,176,107,228,247,250,
69,239,41,66,15,136,130,23,117,126,84,229,189,243,37,209,115,105,110,161,157,255,177,217,
147,215,235,239,124,204,129,198,187,56,22,12,19,50,161,161,123,8,234,185,126,236,88,119,
114,37,167,55,106,90,210,147,51,35,236,42,145,232,226,118,29,53,3,164,137,178,111,40,
46,121,210,207,43,61,62,28,31,0,113,72,50,56,223,152,171,62,55,40,233,192,188,71,
123,4,191,225,82,6,69,158,207,171,34,112,228,104,231,113,66,22,124,136,217,29,157,232,
159,5,4,134,245,161,46,107,187,100,105,65,6,114,159,221,133,205,200,76,62,96,107,162,
139,46,78,156,102,51,15,1,164,127,71,253,180,102,132,127,249,153,47,127,227,160,227,6,
50,230,136,123,160,52,186,156,180,101,154,111,60,86,229,76,157,42,193,22,63,211,51,164,
193,119,238,4,12,54,212,48,81,125,50,108,224,93,138,227,185,49,163,50,77,102,65,177,
179,165,130,54,71,176,61,233,13,115,67,107,80,84,111,196,220,100,111,228,85,245,81,172,
29,28,167,156,191,93,67,165,243,93,140,113,89,121,31,235,116,32,250,69,80,132,122,245,
103,117,128,74,87,206,187,191,31,248,65,7,25,183,5,225,214,201,248,218,33,103,155,221,
222,249,105,204,104,92,158,123,147,154,110,228,58,241,61,174,186,208,30,120,126,113,248,148,
158,87,181,177,241,255,236,159,109,155,104,81,43,178,177,39,171,94,103,177,7,222,52,38,
3,126,100,134,255,69,47,177,64,91,78,225,4,73,172,186,223,139,213,144,153,255,8,198,
232,213,193,80,73,80,118,23,82,149,77,243,98,241,197,108,124,43,77,95,58,30,14,143,
54,228,22,194,96,225,123,171,7,233,1,82,173,203,75,106,28,222,221,100,184,244,162,9,
84,94,48,103,112,142,254,20,244,125,126,41,11,211,187,170,210,187,145,246,213,93,199,127,
51,15,247,79,26,213,48,236,122,121,94,50,200,30,193,64,56,164,236,215,219,109,92,255,
74,175,246,246,88,194,153,98,105,16,114,88,67,18,105,223,50,218,186,251,149,65,184,253,
188,54,195,126,143,158,104,76,116,191,46,192,112,132,130,62,171,80,55,90,148,207,24,232,
122,15,69,37,104,13,140,120,32,23,62,174,154,86,80,74,123,209,176,156,164,254,213,107,
85,128,155,238,153,158,0,161,83,222,183,120,174,114,26,168,106,146,176,172,63,8,245,39,
168,181,65,224,50,98,63,153,212,141,104,123,94,200,220,228,154,31,171,215,90,155,95,233,
40,41,6,28,111,159,140,135,13,84,19,170,95,109,240,251,45,61,120,156,5,64,155,53,
210,28,168,224,115,150,28,41,70,85,51,15,151,157,173,146,152,35,119,165,41,20,151,101,
166,60,208,88,250,181,241,14,150,188,159,33,211,64,109,10,242,172,115,107,216,39,205,38,
162,197,49,84,58,51,211,165,116,7,215,91,69,239,205,94,109,152,67,243,75,161,112,49,
5,180,116,57,58,254,189,117,26,53,105,218,128,174,97,14,233,246,50,106,186,105,20,182,
149,236,111,163,22,124,223,220,96,15,233,163,84,188,252,9,80,14,252,26,230,90,115,44,
211,53,163,42,68,230,145,235,85,36,41,151,179,245,129,168,110,54,18,148,149,28,17,163,
65,148,232,184,184,45,53,41,226,9,209,176,32,202,46,176,64,130,24,39,127,57,141,232,
8,136,239,107,199,137,40,191,196,50,55,217,1,116,104,117,168,136,102,5,26,190,28,101,
77,207,48,127,231,2,254,157,51,179,238,108,171,70,2,230,11,133,40,232,254,84,58,91,
88,98,180,189,242,154,87,122,35,71,44,128,110,131,218,177,67,213,88,53,227,22,221,217,
143,242,19,60,82,226,45,166,70,70,173,78,27,245,231,11,171,231,31,188,40,107,81,181,
57,139,172,140,77,229,84,1,61,24,209,243,249,136,167,52,158,211,213,147,161,34,169,184,
164,25,197,147,106,219,88,204,88,107,30,211,232,141,162,98,250,215,229,185,140,233,10,217,
171,32,174,77,197,126,162,14,175,224,143,34,164,111,114,
};

/* clapper40: 2776 bytes */
static const uint8_t lva_clapper40[2776] = {
76,86,65,49,2,32,40,0,40,0,24,0,83,0,32,0,16,0,0,1,216,10,0,0,
0,0,0,0,146,199,29,126,0,0,0,0,160,106,119,23,180,115,119,48,87,61,72,94,
197,129,135,78,97,67,82,148,187,116,122,111,78,52,66,255,94,68,84,207,173,106,128,142,
237,185,185,97,111,69,87,254,192,118,126,171,238,185,185,132,166,111,128,213,145,99,121,255,
174,93,126,253,186,117,135,222,240,188,189,154,160,109,125,255,185,104,138,255,175,118,127,255,
203,128,127,238,190,119,144,255,245,191,190,180,194,128,129,255,210,144,163,254,241,186,188,210,
230,172,181,255,250,201,199,230,246,191,195,254,255,207,206,255,208,187,73,233,161,202,202,219,
195,226,35,243,225,190,64,6,150,247,119,84,206,243,209,138,130,28,190,22,220,107,53,168,
109,185,148,247,127,50,254,30,33,86,248,255,70,181,245,0,153,189,50,230,160,183,121,98,
205,106,181,152,77,42,248,91,240,184,122,221,45,4,190,86,45,100,250,164,214,9,244,160,
202,53,142,213,251,190,252,127,177,213,74,238,67,41,12,254,212,30,199,161,14,188,105,74,
217,254,122,207,238,192,159,145,216,207,179,92,199,197,71,215,127,193,159,229,116,204,132,79,
88,234,16,102,61,98,226,223,176,25,99,54,218,9,191,226,130,69,145,56,140,149,69,139,
168,77,116,195,243,89,185,119,222,85,75,142,130,83,24,110,248,217,22,59,76,72,199,87,
38,76,237,13,186,173,234,86,100,194,28,245,189,79,166,66,152,37,208,228,118,166,163,132,
243,90,106,70,134,253,199,237,12,128,12,31,164,2,67,191,197,238,225,47,220,230,83,178,
169,27,211,20,188,5,126,91,138,190,117,71,201,6,18,29,218,33,165,72,206,25,137,81,
240,107,158,18,167,208,171,39,10,85,81,114,152,15,28,174,85,113,24,85,182,156,156,174,
45,133,107,217,123,193,89,85,22,56,113,74,132,43,62,173,199,57,26,139,130,165,137,47,
14,208,250,178,92,207,112,42,148,62,29,192,49,169,54,249,10,101,126,109,89,189,209,11,
198,174,63,100,24,147,236,220,141,15,215,213,249,173,118,34,229,0,180,218,52,39,159,102,
164,51,125,37,211,57,90,128,209,4,147,78,121,58,182,134,35,169,193,16,242,221,34,140,
196,147,147,148,138,151,185,46,190,190,206,174,74,236,5,42,100,239,88,50,119,200,178,19,
5,154,93,144,217,233,197,125,41,244,178,68,177,97,203,57,194,117,193,49,252,8,47,247,
40,139,148,119,177,220,49,11,77,66,141,11,240,62,54,237,172,190,4,22,28,255,44,79,
195,215,100,235,152,135,99,155,220,198,214,79,14,188,201,235,46,12,103,211,77,172,66,169,
184,138,4,227,147,224,104,206,195,111,254,80,121,94,151,130,10,91,50,194,244,0,202,77,
139,112,16,38,249,152,83,67,177,90,227,254,45,171,58,113,246,164,18,14,195,226,68,53,
205,220,93,8,248,119,0,143,248,25,41,230,18,239,99,231,228,79,68,244,37,46,69,238,
3,147,234,59,233,237,92,67,245,74,129,42,126,164,70,79,11,156,244,218,26,3,97,95,
188,233,220,116,7,104,163,9,239,114,25,124,174,71,61,34,46,27,134,51,148,84,248,130,
169,181,169,183,110,250,124,69,175,110,214,115,128,122,219,84,172,144,50,47,62,82,125,237,
153,115,2,73,93,136,200,204,173,248,0,127,244,162,235,109,216,89,222,2,98,200,190,146,
177,214,134,4,171,85,210,216,24,231,88,226,51,160,66,88,49,73,24,140,118,94,249,38,
0,253,40,242,141,26,201,128,121,67,90,13,151,177,81,79,242,185,29,186,223,246,248,165,
1,72,60,215,41,66,239,25,43,55,78,201,63,66,0,66,180,250,156,185,51,224,31,214,
232,69,36,188,138,29,98,157,11,149,248,84,152,4,235,5,142,42,17,19,220,255,162,129,
135,216,209,1,165,16,180,81,86,141,147,211,19,122,234,254,229,112,237,237,108,68,43,227,
68,65,27,35,152,130,77,109,136,168,102,95,162,17,88,41,222,163,96,221,234,234,54,27,
123,233,232,185,186,110,218,108,163,53,27,77,12,26,66,39,62,39,137,12,226,73,118,62,
164,186,69,186,122,23,147,234,170,4,182,234,218,41,163,39,29,173,21,24,167,252,94,188,
65,176,124,18,83,135,106,69,236,172,100,207,94,148,18,191,205,206,119,192,68,93,202,189,
211,237,80,247,42,124,137,155,8,230,97,255,181,184,212,49,171,154,238,189,29,152,53,115,
69,227,87,45,188,96,229,238,104,30,32,12,211,190,152,83,236,90,83,129,179,61,74,168,
188,159,209,215,214,207,164,65,60,86,165,213,211,14,231,88,191,170,51,176,123,89,21,252,
26,124,255,218,104,251,32,221,15,83,66,127,78,1,167,97,74,18,244,96,4,195,144,38,
212,236,17,124,253,3,204,151,184,30,48,119,121,13,25,192,132,123,32,250,14,173,246,207,
44,71,28,3,159,193,124,137,8,118,149,210,180,122,151,70,160,79,153,197,129,185,124,19,
56,181,143,235,210,19,39,41,46,244,75,219,207,228,72,110,111,159,117,14,150,9,233,9,
125,223,99,191,154,170,50,210,98,19,186,19,158,173,152,55,6,165,78,236,176,155,21,57,
54,140,58,218,88,65,248,149,122,147,113,15,92,127,37,2,136,172,13,105,75,78,223,193,
232,121,48,47,50,139,189,240,224,104,236,208,194,72,216,170,38,142,68,32,247,216,156,118,
162,43,123,157,87,220,255,51,192,153,32,129,157,31,33,150,230,48,203,163,140,227,150,163,
49,239,144,2,222,196,44,40,248,95,182,132,196,45,138,162,4,73,83,125,40,203,195,180,
72,181,4,170,148,166,208,183,164,104,63,199,162,254,5,29,192,75,71,158,192,96,255,82,
127,189,117,157,182,17,3,50,75,133,131,252,60,112,174,69,119,38,28,60,1,173,181,44,
58,74,130,126,70,126,79,119,234,249,25,143,22,14,7,37,134,229,54,203,195,152,250,105,
17,2,241,27,141,59,36,38,189,224,146,230,231,169,1,207,8,193,215,0,148,0,171,254,
133,29,22,106,81,102,239,254,190,144,105,67,16,210,150,234,167,55,162,96,150,145,236,146,
113,159,46,51,139,51,28,238,9,249,27,78,209,73,43,146,52,134,196,216,186,139,153,233,
4,57,188,233,100,129,213,70,9,122,237,17,59,162,20,124,181,175,251,39,156,50,233,160,
170,147,195,132,82,0,234,13,247,203,148,159,254,142,57,8,237,9,88,14,15,9,26,108,
114,239,153,216,100,76,50,24,138,11,198,217,129,142,162,62,219,186,202,52,131,0,10,153,
214,154,28,141,97,195,117,153,94,70,60,202,147,245,187,48,220,107,254,204,149,120,123,115,
189,37,56,193,178,118,111,19,60,117,0,79,253,138,163,157,60,242,111,66,119,106,200,109,
92,224,138,138,30,240,119,176,205,112,143,230,239,190,200,16,42,61,103,213,195,226,140,129,
154,122,181,49,187,185,126,54,214,147,39,69,198,21,155,94,227,165,232,190,47,158,173,217,
200,5,172,119,49,75,248,62,32,132,127,95,168,19,21,79,25,91,29,152,50,19,10,1,
9,174,226,116,161,206,231,31,66,30,87,172,131,2,166,101,150,24,199,244,218,142,12,134,
197,102,104,219,188,90,150,113,213,29,152,143,19,174,224,155,105,246,186,158,86,68,11,109,
212,191,51,11,75,154,228,161,131,32,144,155,108,142,196,22,44,123,127,7,164,7,86,11,
119,59,6,129,151,206,131,70,30,159,137,83,160,81,217,0,167,142,23,210,236,248,153,71,
163,104,0,188,4,27,158,93,44,89,37,196,126,86,192,129,33,65,149,143,134,53,127,79,
125,103,165,126,221,149,153,4,249,203,250,1,254,94,223,78,189,64,174,134,32,152,102,76,
196,20,177,76,113,67,15,85,136,106,207,242,52,17,157,140,96,24,58,83,62,92,5,174,
108,71,120,143,145,40,108,8,138,58,244,161,230,43,186,164,98,120,246,176,137,29,98,77,
222,14,33,47,102,254,199,59,220,223,4,207,137,224,6,113,1,188,116,88,198,8,74,197,
234,199,113,1,209,221,147,215,184,28,187,251,38,50,145,48,88,30,65,23,164,55,98,62,
178,54,29,74,163,133,117,132,137,54,154,141,101,237,3,243,233,24,113,47,107,156,123,165,
31,6,146,89,35,197,39,250,156,66,224,41,196,109,252,51,21,244,65,185,192,8,199,62,
217,115,209,164,111,18,240,124,194,222,185,191,79,221,155,125,97,111,153,40,198,83,68,32,
216,207,235,63,118,127,212,76,174,245,63,213,42,48,199,134,213,2,193,34,198,218,178,166,
204,251,219,67,129,67,21,121,222,58,97,169,137,238,29,39,223,38,169,50,55,240,31,215,
217,106,37,119,195,196,49,82,76,86,245,197,238,0,74,70,52,255,209,238,72,225,137,250,
138,43,230,139,68,8,78,148,125,178,12,172,228,225,44,161,245,53,170,47,14,205,44,229,
211,136,51,113,141,76,194,13,227,175,1,218,63,133,245,109,203,202,66,24,135,128,58,145,
208,94,227,93,242,42,91,212,15,27,100,203,111,56,58,39,165,235,74,141,166,114,46,225,
19,140,197,217,113,248,68,141,51,38,75,214,204,90,211,90,211,229,27,151,72,0,109,90,
4,14,173,65,11,55,107,245,42,244,224,27,179,145,91,210,93,64,57,54,116,7,114,182,
242,246,148,68,98,110,250,189,178,114,255,58,122,62,38,49,195,184,168,16,135,182,92,217,
113,52,88,105,226,16,33,38,241,151,170,97,90,206,102,226,59,153,220,23,44,133,29,151,
233,43,237,194,242,164,161,226,212,231,36,199,180,94,244,152,166,35,161,75,77,219,214,70,
188,68,86,12,134,95,11,138,240,247,212,117,49,16,190,81,166,4,154,61,233,177,202,178,
105,61,63,248,223,62,179,222,39,84,165,110,205,92,166,179,100,64,118,150,61,239,228,190,
28,58,197,27,237,227,54,154,204,4,82,87,44,205,8,205,122,129,205,210,149,162,200,96,
34,124,76,129,5,72,146,89,9,61,151,61,220,37,66,214,78,155,79,249,50,133,174,156,
223,41,160,100,253,167,226,71,39,45,66,85,168,109,45,135,32,97,145,68,96,187,193,236,
197,73,76,61,212,51,173,162,235,232,53,214,58,1,167,110,222,134,152,8,93,15,212,69,
31,133,12,214,203,29,115,249,111,247,187,76,83,121,123,184,187,224,230,6,172,195,214,70,
33,164,85,171,253,100,99,103,122,232,220,245,198,51,25,147,44,27,28,171,204,202,191,7,
18,221,33,136,23,36,72,84,233,235,235,57,139,176,83,235,228,112,125,81,20,218,109,218,
211,189,16,58,21,83,121,39,102,19,117,106,46,25,97,131,78,145,70,56,169,235,126,239,
203,202,55,245,141,163,148,11,39,119,53,7,172,179,226,236,249,151,189,44,61,211,186,152,
32,67,78,129,57,149,130,145,154,32,112,39,119,215,243,62,251,253,146,27,6,146,243,61,
207,70,223,33,208,1,179,34,197,174,174,130,208,127,145,95,14,154,183,170,175,2,91,48,
119,129,108,98,151,37,243,10,202,165,26,147,24,232,28,92,116,204,77,126,24,67,186,191,
51,128,32,61,200,160,4,64,195,84,236,100,94,117,78,218,0,190,72,50,244,33,225,24,
68,228,198,75,109,195,148,89,188,91,22,225,248,239,205,111,172,104,61,132,136,252,169,44,
4,122,101,77,132,166,171,187,20,165,130,20,132,102,99,65,112,127,195,230,22,73,136,88,
179,107,245,190,208,81,55,245,14,138,122,34,216,216,135,0,45,105,134,116,80,166,52,72,
105,36,3,184,165,28,46,121,51,20,163,38,93,141,153,92,195,208,180,229,230,85,205,43,
243,169,200,28,66,166,186,248,138,90,228,202,137,176,18,88,146,246,226,246,85,226,245,90,
110,127,99,236,8,30,151,220,92,121,44,247,248,191,231,32,250,139,78,243,27,64,222,146,
177,209,254,184,137,51,170,96,6,82,125,186,236,69,117,216,50,56,110,14,254,63,147,104,
179,186,245,187,63,67,81,60,53,168,76,77,150,102,249,133,147,225,37,173,27,91,126,43,
141,121,77,34,79,130,175,211,217,183,110,65,225,112,127,218,
};

/* dish40: 4203 bytes */
static const uint8_t lva_dish40[4203] = {
76,86,65,49,2,32,40,0,40,0,24,0,83,0,32,0,16,0,0,1,107,16,0,0,
0,0,0,0,82,16,84,233,0,0,0,0,196,146,133,21,194,154,149,40,240,116,57,68,
183,168,177,62,242,117,58,99,187,175,182,83,170,158,165,106,243,117,58,132,187,171,180,119,
243,117,57,165,162,150,157,151,244,118,58,193,161,154,158,173,208,197,205,144,193,143,169,195,
189,184,189,176,156,147,153,218,193,146,170,216,204,192,200,191,162,156,162,237,194,149,172,235,
201,190,198,213,174,167,174,252,192,159,174,255,197,177,187,254,216,204,211,226,201,188,198,255,
219,191,206,255,218,207,214,254,230,217,224,255,245,233,239,255,208,146,200,117,85,72,159,209,
150,229,117,121,82,94,26,71,10,195,96,90,156,160,196,60,64,130,35,183,184,204,148,45,
22,20,11,132,105,231,223,173,169,215,14,142,87,249,118,163,232,151,51,58,30,67,133,53,
170,3,53,33,203,213,37,13,75,226,26,231,175,129,226,107,49,8,245,38,42,240,246,140,
126,73,181,125,91,52,113,240,239,184,133,176,48,54,161,74,230,176,71,251,167,159,74,226,
6,253,14,243,9,99,107,59,187,50,132,246,165,212,179,255,202,221,104,142,196,124,104,45,
213,2,154,135,227,238,131,184,118,114,162,59,192,126,10,26,68,95,2,66,93,191,144,82,
213,225,218,79,92,40,185,129,121,206,155,199,215,2,222,95,108,87,97,203,27,145,37,98,
3,90,201,107,142,203,173,176,136,215,96,89,206,139,153,34,51,237,1,25,90,106,212,46,
152,12,131,223,114,5,192,53,166,205,243,23,106,89,236,26,39,172,46,131,27,23,16,114,
68,226,220,30,71,60,10,168,34,205,84,210,97,58,182,157,63,213,157,152,131,146,193,78,
179,9,37,131,50,216,220,216,247,131,207,25,103,1,112,13,208,41,36,37,93,57,31,50,
211,31,103,248,157,62,109,211,206,238,7,59,148,239,201,255,10,53,99,67,247,81,82,24,
90,4,171,169,245,179,96,242,161,251,70,199,89,206,151,111,62,95,182,235,59,212,198,245,
47,189,234,111,7,78,76,85,202,116,68,21,243,201,154,13,17,94,90,201,105,231,251,7,
223,43,66,3,237,115,59,117,210,18,250,239,37,30,183,30,211,111,252,194,141,62,95,225,
87,219,231,93,206,136,190,182,10,49,56,100,247,39,200,120,81,171,191,88,158,225,200,30,
25,172,119,47,158,137,138,92,191,75,2,182,217,51,44,176,223,236,121,32,32,96,156,218,
255,83,24,189,210,167,55,153,182,241,2,159,94,7,135,92,105,118,81,7,96,46,101,159,
1,145,140,149,36,223,121,6,23,247,106,173,98,129,235,180,102,67,154,20,231,195,180,29,
3,51,38,218,56,57,172,26,171,212,234,195,48,4,15,220,194,177,3,135,151,252,118,54,
51,6,22,178,159,136,167,162,132,183,241,55,149,91,130,5,110,245,94,197,187,146,66,141,
38,110,235,128,70,231,103,111,68,97,38,126,43,195,232,178,57,18,255,7,161,114,104,227,
64,1,4,165,31,224,236,155,56,46,254,167,71,240,63,90,151,254,101,122,231,185,126,144,
189,77,145,20,120,254,199,230,77,115,103,94,71,190,61,63,101,250,117,108,67,136,65,113,
155,122,226,49,51,202,111,171,74,251,193,153,42,52,69,180,213,71,81,143,188,47,181,68,
55,72,2,248,137,57,103,12,235,199,225,232,220,119,82,28,184,91,93,197,93,179,88,111,
197,136,21,216,7,49,157,81,221,166,149,194,183,225,222,77,99,25,255,231,200,164,101,185,
174,49,155,115,92,10,149,39,254,101,130,87,26,115,247,106,176,209,80,213,178,136,220,52,
248,222,179,17,175,171,123,149,176,91,160,154,31,43,250,38,124,228,202,149,245,179,116,48,
85,42,209,183,227,187,116,201,211,244,175,89,148,142,117,183,111,140,242,254,202,65,101,218,
236,167,103,90,26,154,177,57,235,192,105,66,211,32,107,172,52,102,250,105,71,92,238,85,
132,58,156,253,156,8,39,181,203,174,95,116,120,159,38,235,156,131,56,19,77,172,5,222,
248,233,239,140,51,228,139,79,100,128,18,199,145,194,37,44,166,48,178,156,152,191,188,123,
116,84,247,248,17,93,141,249,143,180,164,84,143,204,130,117,123,168,92,71,45,201,155,142,
224,248,118,145,229,221,73,71,76,220,157,104,55,147,132,137,87,37,231,15,216,91,212,169,
242,183,254,147,108,162,203,251,19,38,156,40,191,204,173,151,72,66,50,189,228,205,29,68,
8,205,222,226,129,189,109,127,198,15,38,235,81,229,149,50,231,43,178,160,88,183,109,242,
53,71,100,22,176,209,239,210,231,118,24,87,241,44,198,39,37,67,241,72,6,139,10,235,
190,131,73,206,4,128,30,134,135,65,168,136,195,86,66,73,233,145,169,96,125,96,208,207,
232,110,46,211,155,190,215,134,103,16,97,231,55,223,151,17,28,150,251,216,41,189,247,140,
149,236,79,53,20,225,55,83,17,183,161,181,204,202,68,17,26,186,234,231,255,235,50,169,
180,204,197,14,222,157,41,225,131,192,43,51,250,23,86,200,225,189,177,96,89,174,219,144,
48,60,215,100,210,208,64,13,67,9,37,232,237,174,162,177,107,189,148,182,45,165,28,241,
251,118,150,76,176,85,160,179,191,18,181,91,236,37,253,137,234,179,115,216,18,192,14,0,
152,85,11,195,18,75,54,69,203,60,248,219,175,19,249,37,34,25,90,118,170,140,10,80,
172,54,124,50,137,54,115,78,162,217,177,180,101,239,187,174,75,67,185,63,126,35,176,43,
48,170,252,171,36,158,20,178,38,104,145,138,92,252,155,220,190,16,74,166,247,21,71,52,
153,170,208,241,124,81,210,238,55,241,76,74,156,253,205,36,42,110,40,58,22,86,139,151,
75,190,241,71,62,85,255,240,20,200,29,21,247,186,250,240,84,122,43,75,167,179,112,246,
215,232,245,13,96,194,122,113,79,228,108,82,58,212,178,131,163,85,166,24,158,81,149,130,
181,63,146,7,126,234,242,24,30,99,51,110,140,35,194,45,96,0,28,220,174,127,47,74,
107,95,219,19,63,159,180,78,110,81,227,128,70,221,165,82,64,119,97,18,82,111,193,31,
200,150,34,162,154,163,154,62,7,141,97,193,128,120,47,124,157,211,149,196,36,81,37,88,
9,249,182,237,129,1,243,185,100,190,176,90,21,182,245,10,107,207,79,174,100,14,151,92,
219,31,156,40,164,94,246,67,252,6,159,133,194,146,15,27,3,80,247,1,202,195,199,38,
5,96,17,217,154,13,220,45,55,99,69,196,148,125,138,22,69,148,123,157,235,3,75,54,
0,51,101,84,219,189,111,17,197,255,157,114,220,53,99,187,177,186,90,238,32,158,185,137,
149,185,192,254,186,201,156,54,84,62,159,223,141,129,171,198,99,66,217,171,230,139,96,83,
181,191,207,158,30,5,9,113,238,192,58,161,124,51,198,168,179,229,250,20,212,142,184,198,
239,98,215,96,6,178,136,11,15,101,102,205,21,65,43,86,123,54,157,178,40,140,218,97,
63,204,200,169,25,74,12,120,248,44,6,191,47,53,21,46,27,161,59,164,254,190,6,203,
236,204,62,202,26,60,138,172,31,157,112,189,116,105,57,160,196,52,199,238,212,208,108,62,
88,108,48,245,121,134,86,164,35,206,201,120,74,195,161,101,42,105,255,116,95,87,141,70,
159,18,60,116,60,224,61,40,109,113,248,239,97,7,155,100,56,176,251,252,0,93,78,33,
193,52,48,119,15,184,103,127,28,44,72,162,14,25,66,223,89,216,70,58,223,201,131,59,
47,191,149,175,0,159,215,179,163,116,140,187,78,76,19,36,130,236,23,95,184,149,234,9,
52,227,65,20,133,138,181,178,89,222,228,229,184,1,247,118,200,198,160,183,56,37,30,248,
238,247,184,36,220,220,59,165,31,113,21,190,200,29,59,230,235,50,65,72,253,204,5,174,
122,219,195,217,69,103,19,163,45,234,47,76,237,179,218,229,231,212,189,5,38,114,255,43,
249,249,111,1,123,80,202,201,98,191,128,131,150,181,213,159,90,212,89,72,81,153,60,181,
173,49,219,116,36,108,84,12,203,101,0,108,234,47,8,175,104,197,182,160,40,105,203,103,
58,33,194,224,5,67,221,83,92,22,51,107,194,60,15,134,113,69,187,51,21,129,29,193,
90,237,50,10,62,181,37,56,68,241,45,43,212,161,51,163,226,226,150,201,174,98,75,178,
69,182,226,142,77,109,83,67,203,248,82,254,188,44,132,157,144,184,216,222,124,18,38,251,
188,167,165,165,139,66,123,182,21,240,10,230,8,7,46,186,108,135,198,33,145,98,34,245,
138,209,101,77,107,231,109,188,224,59,182,142,167,8,12,0,183,175,137,189,160,227,112,240,
152,139,96,43,114,119,57,197,202,159,81,12,178,108,167,162,38,229,217,57,32,24,160,118,
136,33,116,32,66,175,169,121,217,228,94,152,30,144,15,69,6,56,253,243,96,192,178,88,
226,240,59,100,81,224,211,232,148,38,150,74,201,173,128,252,186,253,148,204,90,206,105,164,
117,146,108,184,35,214,144,154,12,181,149,238,201,49,213,200,42,244,81,171,197,214,224,207,
16,90,44,198,163,93,231,230,255,13,105,13,115,137,254,137,202,145,60,157,40,190,104,178,
160,167,198,165,75,234,116,90,176,87,142,229,103,96,63,106,3,126,104,150,11,4,250,45,
210,221,177,151,195,17,243,119,157,113,105,156,92,136,18,5,239,1,237,91,104,132,229,91,
153,73,16,16,181,45,60,49,39,35,176,28,102,172,179,151,10,193,3,84,156,205,208,96,
215,87,106,129,132,107,159,235,75,50,166,71,0,156,93,67,101,85,204,104,4,13,239,51,
176,36,248,8,250,195,159,251,180,11,24,233,38,48,180,157,37,249,52,11,92,74,9,196,
105,191,112,199,77,109,46,96,195,208,250,162,94,125,191,132,105,155,95,213,151,66,106,38,
202,227,88,44,68,78,90,36,124,45,125,130,134,101,144,79,43,178,55,132,83,247,126,8,
139,227,182,215,49,217,54,34,7,13,158,98,181,228,193,72,124,71,124,230,25,213,71,208,
19,121,35,89,95,244,47,174,83,95,242,224,184,136,9,135,9,232,20,118,253,203,211,173,
2,199,203,238,135,54,103,80,13,91,234,95,101,127,211,69,146,24,254,174,119,83,185,128,
22,120,166,61,54,116,235,47,245,79,1,210,79,104,50,152,211,100,240,83,245,171,122,122,
174,7,187,213,148,32,13,71,202,152,150,130,246,167,159,234,42,93,6,239,27,127,11,17,
117,97,19,39,187,43,160,126,42,133,131,111,210,221,160,16,230,156,159,160,198,90,2,8,
121,151,58,20,58,92,201,47,154,32,100,168,255,92,69,207,225,111,155,54,79,84,82,105,
102,95,34,188,83,35,142,165,29,205,92,187,17,93,50,55,162,151,63,127,62,97,95,57,
241,235,76,82,40,117,150,225,180,159,42,96,40,206,135,102,92,124,8,214,42,6,239,120,
54,72,68,156,224,19,248,232,205,161,26,177,105,24,60,139,80,193,139,38,104,14,176,158,
184,140,234,22,42,15,35,48,79,127,116,222,67,31,70,146,229,131,249,29,154,129,210,49,
49,115,192,95,144,104,112,54,145,196,162,202,113,125,62,186,194,93,90,236,89,118,26,175,
199,112,34,18,216,183,39,232,233,183,29,49,234,158,247,11,251,221,162,196,45,15,25,207,
7,139,144,144,145,66,218,108,197,220,25,134,93,170,36,123,255,219,88,84,113,114,2,50,
231,86,225,241,219,221,58,142,152,88,59,182,157,119,216,38,85,78,123,126,31,159,13,0,
36,62,118,87,162,13,221,244,105,219,212,239,246,97,64,38,180,201,204,44,110,66,248,248,
88,245,72,38,85,112,198,43,27,0,132,72,241,27,69,36,96,234,166,105,249,108,53,203,
159,227,158,137,121,20,80,136,126,157,19,68,220,98,81,70,32,206,154,127,145,39,140,252,
25,250,253,127,24,44,9,85,55,100,0,81,7,179,208,235,29,23,203,42,119,165,208,236,
188,240,8,131,37,194,115,237,124,5,25,120,92,73,103,239,223,4,193,55,106,222,211,182,
89,131,250,140,199,200,80,231,29,8,123,188,249,240,8,252,55,162,28,67,47,235,137,159,
19,223,176,179,30,207,115,172,47,68,239,227,133,118,121,8,251,156,248,63,194,237,224,226,
218,221,236,61,125,240,57,175,38,116,242,237,86,151,249,240,241,45,103,153,166,216,12,28,
116,121,52,226,59,243,150,252,111,151,156,154,24,246,24,220,130,58,88,209,54,124,213,92,
51,186,198,190,78,33,33,2,145,201,224,203,135,44,105,224,62,214,69,136,79,206,166,180,
19,105,38,132,70,86,240,50,129,157,227,63,136,124,167,186,27,226,196,190,84,241,221,108,
146,231,178,232,62,241,211,161,124,160,160,102,10,109,113,36,150,137,72,68,135,19,54,88,
144,156,197,199,136,3,201,188,89,22,41,122,155,197,246,166,215,131,16,94,76,246,178,7,
50,158,230,233,23,20,192,154,239,212,31,31,4,240,69,245,193,68,248,94,208,248,235,177,
143,94,215,77,237,179,202,26,63,201,162,173,147,46,201,40,192,220,50,162,30,142,229,152,
11,92,173,122,206,195,197,133,253,83,33,255,118,130,97,221,71,254,238,58,90,217,218,210,
243,210,80,199,85,223,16,31,226,47,38,56,79,50,121,47,215,24,242,106,195,138,208,246,
174,220,123,21,77,193,159,69,69,31,236,254,164,159,216,119,220,110,50,32,65,122,246,160,
37,206,232,119,118,94,166,15,213,38,16,38,193,51,213,232,188,206,153,156,215,180,122,12,
234,253,196,136,121,141,218,173,164,7,93,69,213,93,67,228,181,161,223,25,75,191,66,180,
165,99,110,20,209,123,93,153,224,194,182,136,47,61,248,40,48,62,126,147,106,123,35,146,
119,100,103,52,162,188,32,66,119,214,143,67,74,168,112,147,101,101,121,138,206,49,160,87,
164,211,150,127,254,184,234,1,89,53,190,164,1,156,43,190,207,81,131,15,57,84,158,68,
42,191,173,204,120,127,240,57,25,107,4,164,31,144,154,199,58,114,44,14,3,246,95,160,
146,234,137,162,26,56,148,51,164,214,108,61,199,104,159,57,252,71,96,112,36,235,246,153,
136,22,236,127,185,192,242,60,11,44,156,190,193,210,19,88,107,53,153,60,51,120,192,130,
18,97,253,154,174,232,143,184,22,234,82,153,138,88,209,85,234,160,94,225,2,27,84,199,
212,164,78,149,201,183,176,252,191,9,107,87,154,66,174,80,226,231,158,135,81,62,126,138,
115,145,30,232,33,64,224,194,51,101,86,218,169,46,7,59,113,67,51,57,152,113,110,32,
162,230,234,62,111,99,101,49,101,57,64,135,46,250,127,40,182,143,225,109,131,245,182,194,
203,127,56,239,168,72,231,101,220,145,194,80,76,170,219,2,13,220,15,56,197,63,95,163,
120,108,161,198,92,38,79,41,87,198,90,249,101,55,146,15,141,210,133,222,225,192,228,133,
67,215,215,207,130,162,61,245,189,212,38,171,88,196,77,207,88,65,224,213,77,28,12,6,
93,234,108,224,203,166,54,139,246,79,65,101,238,88,250,107,200,3,248,34,168,131,113,180,
210,20,247,45,125,252,205,134,62,59,221,41,117,68,187,72,75,255,139,156,250,211,186,166,
159,37,156,121,50,53,140,131,3,73,105,72,132,127,151,180,112,199,214,144,186,110,131,106,
157,138,198,154,141,245,72,107,118,196,240,214,187,144,27,35,166,87,135,194,157,104,42,99,
119,15,222,205,235,81,61,231,160,201,84,66,136,64,240,23,96,231,56,244,227,189,43,187,
241,6,251,12,159,43,36,216,85,81,144,205,39,25,254,174,216,124,146,170,51,65,42,82,
52,118,88,41,199,40,133,108,19,197,174,24,22,227,3,250,24,42,92,227,18,87,204,65,
126,107,206,27,109,36,132,189,135,170,73,111,243,100,210,42,55,193,62,75,202,216,22,182,
212,104,93,121,68,20,192,69,229,166,72,107,168,244,244,184,104,36,150,152,24,159,170,130,
73,187,103,80,69,15,2,133,81,158,156,4,173,224,206,60,223,255,59,243,139,199,63,59,
144,165,3,251,44,47,135,165,77,227,160,66,142,109,155,164,97,223,142,9,220,179,184,215,
44,187,116,200,15,40,145,183,227,189,117,132,201,70,52,53,142,157,33,113,236,255,3,134,
5,17,176,186,128,18,56,42,48,173,116,69,205,208,64,100,3,205,204,128,207,116,185,98,
104,204,244,103,148,31,200,237,126,220,202,243,167,230,223,173,26,203,32,188,145,188,118,94,
23,7,87,165,9,42,57,48,9,200,48,72,111,192,26,225,173,187,31,238,90,32,32,68,
52,230,2,142,236,147,208,203,106,206,121,31,223,126,228,133,75,117,117,58,135,23,32,80,
203,122,5,168,81,13,61,43,195,76,83,192,47,120,189,104,217,85,16,150,3,119,250,183,
51,129,245,180,146,65,85,74,239,221,30,91,81,19,181,18,34,85,173,93,86,5,91,76,
102,192,209,241,73,215,80,11,242,128,159,133,153,3,64,198,180,230,240,172,97,161,56,141,
117,67,233,29,169,248,60,197,235,195,199,138,102,181,7,176,3,102,49,113,79,149,48,32,
216,57,253,11,205,191,213,206,155,186,154,59,21,51,216,89,172,30,38,32,215,19,61,113,
72,145,231,236,79,155,127,90,90,178,62,20,29,34,48,232,130,21,156,65,226,47,33,191,
79,241,108,112,107,58,127,213,38,66,64,130,208,95,150,57,30,61,118,206,34,187,103,0,
254,128,168,236,30,242,117,167,214,62,101,89,252,61,46,111,101,55,110,116,141,230,175,145,
183,107,40,21,55,9,24,52,193,53,104,229,48,7,216,61,8,50,63,66,222,39,233,251,
27,42,74,145,163,9,221,195,33,166,103,144,127,209,219,115,146,166,236,230,40,92,134,83,
146,97,80,205,37,16,11,50,204,150,159,26,152,228,71,183,128,25,172,17,21,25,131,33,
18,230,176,73,158,244,189,4,74,20,113,169,183,116,135,109,249,230,198,47,232,28,131,106,
115,213,13,166,194,223,190,115,227,97,153,126,113,16,223,5,109,53,96,36,235,187,76,97,
29,121,191,54,163,4,190,215,74,172,211,189,120,5,115,151,138,150,4,203,80,86,235,157,
131,83,190,21,166,216,213,128,47,228,56,31,164,126,174,148,212,247,144,219,182,5,176,206,
251,160,87,4,61,34,187,132,201,65,239,136,144,81,240,139,92,178,193,119,171,218,167,196,
87,201,212,
};

/* speaker40: 4169 bytes */
static const uint8_t lva_speaker40[4169] = {
76,86,65,49,2,32,40,0,40,0,24,0,83,0,32,0,16,0,0,1,73,16,0,0,
0,0,0,0,240,155,49,75,0,0,0,0,205,162,124,20,217,162,107,42,229,149,71,72,
201,196,198,55,198,193,195,78,233,154,73,104,182,177,179,107,237,158,73,138,212,206,208,117,
238,157,72,166,184,179,181,149,239,157,72,195,181,175,178,182,233,227,229,142,241,156,71,218,
238,145,68,248,231,224,226,165,178,173,175,221,252,188,81,228,251,160,75,255,236,229,230,184,
178,174,176,254,255,191,81,255,191,182,186,255,232,225,227,208,203,190,196,255,210,199,204,255,
240,234,235,223,223,210,216,255,235,223,228,255,247,239,241,255,209,134,29,201,155,100,144,86,
235,51,103,58,22,99,186,111,210,252,45,36,212,78,57,35,33,99,95,43,134,218,77,17,
65,221,84,127,232,89,239,245,60,44,90,198,18,49,188,90,66,143,135,223,138,47,174,18,
116,211,173,240,92,224,138,131,151,74,209,32,35,254,14,117,199,129,101,19,66,63,83,144,
56,101,11,19,244,111,46,178,0,1,101,171,119,137,150,190,27,8,230,247,138,124,111,246,
147,29,243,202,0,24,84,193,65,100,48,57,107,124,29,116,6,73,195,30,129,122,74,58,
20,242,253,212,71,159,79,180,130,99,26,69,8,7,157,231,137,210,33,40,196,19,14,181,
85,210,223,20,86,8,107,181,139,96,46,194,7,193,85,73,25,171,29,45,229,251,119,38,
38,26,181,55,244,192,254,152,158,114,165,43,63,71,235,51,182,40,63,243,115,193,74,211,
202,10,139,136,223,229,87,95,51,250,255,230,7,79,148,161,42,252,27,140,186,147,118,222,
185,245,100,19,177,167,64,30,202,132,178,129,132,199,62,141,79,68,185,139,174,21,90,236,
177,156,25,41,221,185,80,29,243,92,171,94,233,18,113,84,87,227,254,208,173,240,132,236,
109,53,119,87,222,22,211,30,82,130,203,175,228,186,165,0,147,26,25,96,185,17,254,115,
98,61,119,31,205,254,17,181,106,238,69,145,90,145,103,74,234,58,136,142,71,103,82,231,
246,242,147,189,73,17,73,156,245,21,1,2,116,50,114,83,221,167,113,217,135,152,240,254,
214,80,49,217,170,125,164,149,155,247,70,136,185,59,128,89,155,255,137,91,208,188,191,214,
163,215,188,21,5,123,31,27,118,125,137,149,121,202,15,78,83,205,239,145,32,21,10,246,
136,207,153,9,105,79,107,146,183,223,232,242,33,132,224,164,142,227,81,129,84,85,169,100,
111,172,187,237,162,52,231,48,49,65,17,180,149,190,104,229,13,65,181,164,192,189,80,57,
47,231,83,52,129,111,189,62,110,238,117,182,77,60,52,50,205,150,59,3,232,230,6,119,
27,39,100,128,93,198,246,66,104,91,211,66,131,9,160,57,22,243,98,244,83,36,250,9,
194,111,179,208,203,235,189,150,255,68,19,28,185,129,159,211,0,226,222,31,12,80,188,81,
97,196,204,210,117,114,140,214,68,14,32,71,153,92,238,6,144,55,168,45,237,224,77,145,
219,84,255,200,120,23,136,35,58,186,166,7,244,221,189,240,182,143,82,41,40,243,38,108,
48,101,44,178,182,113,241,80,99,90,15,58,96,203,61,15,235,6,255,66,182,160,68,68,
111,238,187,61,74,25,240,26,211,88,69,161,189,33,114,218,229,246,130,249,185,77,51,118,
48,242,201,223,41,202,83,204,219,125,170,197,231,96,180,210,124,87,204,162,1,188,34,228,
63,73,180,121,113,211,111,27,163,143,246,141,19,41,223,51,41,85,191,31,152,227,119,206,
195,81,57,56,236,180,34,220,110,184,100,149,203,210,145,136,231,199,189,82,59,191,239,137,
184,126,119,243,195,24,209,81,125,73,114,131,99,194,229,72,150,174,167,49,118,95,111,238,
219,144,169,167,181,52,21,117,90,111,201,93,75,14,21,92,108,253,130,57,90,15,37,200,
142,51,6,43,108,185,222,237,6,86,9,5,94,71,192,185,116,214,102,149,36,222,124,189,
44,132,37,140,193,64,56,201,70,39,15,115,201,46,66,30,57,58,57,65,172,17,152,69,
162,171,135,211,171,240,234,36,39,184,31,156,134,1,52,176,205,29,138,38,179,60,152,39,
45,11,180,18,86,29,221,165,82,154,37,53,111,29,159,233,161,150,36,156,75,88,69,73,
99,52,159,90,94,196,130,194,18,205,9,250,93,134,115,60,98,124,218,226,122,255,73,239,
103,189,112,180,209,44,134,94,99,106,26,224,72,254,50,159,88,22,125,169,41,192,118,168,
35,104,247,48,110,125,78,105,30,47,249,166,104,5,248,105,113,93,180,149,212,23,158,6,
154,242,33,212,228,39,26,209,118,129,152,117,151,150,233,48,153,6,236,20,94,156,219,40,
165,118,147,32,48,19,98,70,126,147,24,202,240,204,48,12,173,237,74,53,39,211,241,182,
149,181,108,19,70,252,119,183,80,244,213,121,136,168,141,50,189,204,49,55,117,58,31,122,
110,108,207,153,161,161,158,170,119,24,61,247,84,87,68,205,152,44,92,61,55,135,248,55,
147,112,232,39,41,242,25,204,77,252,126,239,189,192,182,32,107,90,206,35,221,14,221,195,
17,7,82,73,251,226,138,218,63,16,43,206,18,230,208,17,56,194,33,226,130,210,240,2,
54,179,35,123,75,3,162,77,215,214,191,191,30,148,207,134,223,9,73,65,9,205,184,118,
135,162,124,0,247,155,161,201,46,179,32,151,29,181,169,141,163,59,5,125,138,109,129,245,
183,234,149,198,70,82,19,129,210,95,87,85,130,228,30,96,195,47,220,247,126,16,142,245,
72,91,226,121,76,9,105,173,205,18,126,112,157,253,52,19,84,202,170,124,166,0,94,142,
120,23,163,75,220,126,123,25,73,100,212,152,81,142,90,108,32,122,121,232,70,46,233,106,
135,184,103,251,174,127,86,218,173,56,126,238,31,129,219,156,60,43,197,190,255,253,145,177,
243,203,119,0,106,159,150,253,156,107,155,211,97,141,10,14,168,62,65,19,50,80,252,11,
74,27,96,90,168,75,211,28,214,225,175,170,133,162,40,227,33,104,34,21,243,34,218,49,
153,73,69,229,86,96,165,186,217,33,64,134,157,246,98,207,80,116,30,35,94,205,173,85,
84,42,8,114,225,238,8,115,123,74,21,210,226,124,197,240,42,239,249,248,110,199,33,157,
251,59,74,145,62,163,242,8,0,240,137,185,236,6,105,4,160,115,175,163,133,143,159,50,
44,181,184,52,107,101,127,92,232,123,13,220,248,222,39,87,206,51,80,23,114,127,127,15,
226,210,133,197,25,13,57,5,253,90,132,8,173,180,206,156,205,228,225,168,245,104,156,242,
138,242,14,33,101,171,14,214,65,239,220,180,165,206,80,66,93,2,73,106,203,70,206,188,
13,104,169,158,20,35,107,58,158,76,248,89,216,169,127,209,254,214,133,198,52,13,189,156,
116,230,210,95,98,68,77,168,59,20,11,80,254,117,144,80,34,151,192,202,186,139,11,219,
185,40,156,109,190,227,248,107,249,55,173,147,63,91,98,85,128,162,2,98,107,127,203,12,
234,216,106,43,245,210,37,13,63,9,50,208,6,212,207,166,159,224,101,251,19,192,21,205,
195,151,114,51,101,36,83,19,196,67,247,199,21,93,70,157,29,67,115,133,210,127,59,11,
253,217,214,123,23,103,66,201,128,99,186,18,224,194,219,62,115,216,86,101,66,77,16,238,
103,207,20,131,204,135,67,169,17,13,249,51,63,211,224,211,202,173,43,217,49,238,169,48,
125,238,99,182,45,92,153,129,248,124,131,252,43,111,12,196,10,38,113,131,150,50,131,22,
162,185,70,205,67,165,38,201,73,100,23,106,26,107,229,138,234,255,159,182,204,191,126,128,
133,22,152,236,130,199,135,223,78,72,78,3,173,212,184,43,125,44,162,128,117,197,45,136,
171,96,85,168,1,243,224,192,13,194,67,132,244,253,221,195,170,22,220,121,165,142,212,157,
99,117,28,166,240,10,109,203,44,174,139,189,232,192,78,165,121,117,194,221,114,244,49,180,
178,235,20,117,253,135,62,241,245,32,110,143,110,7,146,219,36,66,162,39,250,48,174,47,
29,206,156,64,238,244,189,9,226,132,131,95,127,76,52,158,179,147,120,36,217,126,50,243,
120,129,38,155,221,90,193,229,193,60,56,176,19,40,48,129,106,166,203,93,62,254,82,174,
166,221,173,63,31,21,30,26,81,39,22,143,67,49,121,248,42,251,187,95,109,234,8,209,
224,251,4,151,153,83,57,98,209,86,14,112,116,129,224,53,48,192,82,167,140,106,180,83,
106,224,117,244,163,46,24,172,178,239,71,102,216,101,74,39,239,181,55,253,63,50,74,217,
48,236,17,253,237,252,182,30,32,90,2,95,102,120,25,205,7,150,137,77,87,62,198,150,
104,41,116,68,17,198,219,250,128,101,0,14,69,150,29,132,74,164,235,1,92,8,56,179,
126,197,2,72,248,80,49,122,98,245,112,239,50,63,145,104,66,202,34,27,161,152,210,201,
14,228,210,39,59,3,78,208,145,124,4,51,104,99,232,248,137,72,124,101,162,252,66,190,
125,21,141,1,160,66,226,191,109,252,184,73,177,251,74,124,222,11,90,250,142,2,235,118,
123,61,175,8,14,233,206,27,232,110,209,229,29,171,144,16,239,86,3,7,138,226,54,4,
143,109,199,206,138,89,48,97,101,239,236,236,98,52,246,14,147,183,55,1,40,233,162,76,
45,166,144,196,169,33,50,106,166,29,80,188,41,108,249,135,93,70,85,89,223,202,198,40,
104,132,92,181,72,158,158,62,32,95,176,67,202,230,168,66,55,55,31,150,33,237,121,133,
51,38,95,139,142,236,150,243,240,111,109,22,227,61,54,88,240,248,219,169,238,45,145,17,
88,142,230,130,219,88,85,137,18,17,27,158,206,35,52,179,157,99,233,61,251,247,1,105,
214,90,124,218,236,199,96,249,104,121,85,191,109,17,95,176,184,156,16,122,186,193,163,26,
128,133,76,204,150,7,167,80,232,44,45,34,14,214,11,206,241,116,81,223,10,234,185,154,
3,226,211,222,170,44,185,125,16,154,174,168,149,241,104,40,73,11,120,200,191,181,90,31,
141,157,216,170,212,141,115,19,96,80,171,240,186,133,136,118,49,3,213,62,113,214,239,126,
241,91,61,26,43,26,226,103,94,114,76,146,239,170,223,46,128,186,208,35,3,61,126,154,
238,6,113,42,9,142,154,199,193,163,235,4,209,250,1,188,227,68,211,77,191,46,243,185,
106,62,197,142,60,197,203,158,68,41,209,186,169,171,39,96,140,136,41,194,83,13,219,129,
30,19,35,56,66,46,75,139,59,137,45,21,159,173,236,152,139,25,239,39,192,127,144,215,
205,131,166,156,130,123,151,59,53,210,178,92,37,217,78,195,70,189,208,56,147,197,224,82,
198,70,81,143,142,199,112,108,223,74,234,148,113,197,232,120,31,57,170,143,200,214,122,199,
142,92,29,45,80,234,3,81,129,104,0,126,207,239,173,156,237,196,155,30,31,155,141,140,
58,242,134,32,221,66,203,254,236,211,202,2,132,123,225,141,102,206,137,123,249,77,41,158,
220,148,216,20,144,94,242,68,135,129,80,43,238,234,39,193,108,114,128,24,35,166,240,122,
44,158,62,22,4,253,53,32,220,178,211,55,86,24,198,81,93,128,113,240,96,232,135,11,
165,114,246,228,169,181,20,21,20,132,145,115,75,45,91,68,82,43,35,52,229,116,138,154,
104,34,106,55,148,60,193,207,244,22,106,167,40,57,2,164,205,117,93,148,20,194,86,188,
213,157,214,21,232,189,67,154,56,50,157,4,192,107,143,81,35,116,144,89,143,243,92,140,
217,51,53,162,89,165,145,172,25,213,201,209,16,101,202,48,88,126,162,133,54,48,116,40,
13,140,203,243,75,101,139,62,34,152,221,52,64,229,148,17,217,57,64,101,100,17,74,27,
206,222,193,223,250,141,11,90,68,150,253,200,16,241,104,233,251,63,50,13,72,253,33,228,
196,95,108,228,235,117,140,187,159,200,249,42,255,165,77,152,237,242,236,128,104,13,218,189,
103,69,171,68,231,126,123,227,2,154,210,239,124,163,207,79,170,5,32,200,95,195,217,200,
86,194,45,166,26,251,139,190,132,221,58,65,240,38,175,183,87,239,226,241,251,83,236,187,
248,186,182,128,77,71,35,14,145,77,51,169,180,30,21,77,235,162,187,239,190,171,125,167,
145,189,21,88,43,188,244,204,6,228,227,122,149,113,120,246,4,38,121,217,209,175,66,188,
252,220,8,87,176,55,183,150,141,80,135,185,198,226,37,216,219,91,138,36,255,26,34,104,
88,194,69,245,12,200,87,152,84,200,155,60,136,34,72,250,26,38,248,60,37,212,194,64,
9,177,139,141,176,90,13,128,203,133,168,185,65,118,21,40,82,26,112,237,143,51,175,35,
99,235,251,140,194,232,40,41,77,209,77,110,125,236,155,62,65,248,91,111,39,64,213,150,
251,201,250,60,127,212,38,142,115,47,48,9,46,31,149,184,43,60,198,132,37,192,240,6,
39,43,164,10,247,29,209,63,14,122,67,87,159,42,53,212,128,199,244,59,139,54,179,108,
95,5,93,8,179,97,102,178,162,232,141,62,194,220,93,86,134,175,121,19,121,76,144,11,
30,11,121,140,63,197,195,177,64,131,209,146,132,97,9,124,127,154,116,68,177,11,171,100,
12,220,180,41,213,136,99,140,223,57,180,216,62,80,177,106,241,228,18,151,202,218,226,238,
197,75,19,130,53,115,150,157,49,56,137,118,60,188,234,12,0,207,189,9,227,249,67,214,
127,10,200,90,227,241,45,98,111,57,250,153,149,137,11,243,171,39,73,215,200,161,175,204,
98,113,92,96,177,17,246,144,122,247,94,144,225,25,95,193,95,88,210,74,85,197,19,183,
83,84,173,221,236,170,40,29,56,141,222,189,71,178,116,90,28,143,82,214,194,147,203,70,
180,118,184,15,203,92,223,92,196,58,164,58,245,172,80,163,6,190,8,30,38,74,145,30,
22,227,203,155,40,91,189,13,78,62,73,145,214,107,212,56,56,4,160,146,174,213,67,124,
30,163,254,30,71,134,10,108,115,123,136,166,80,118,193,239,201,187,88,232,46,107,87,186,
195,119,239,65,63,130,223,77,66,222,78,27,30,207,25,99,187,40,110,158,21,127,159,126,
148,223,199,243,5,134,47,166,203,70,2,166,142,155,197,218,190,187,231,135,155,8,179,134,
112,254,180,125,172,81,242,139,173,28,155,167,9,107,119,223,79,181,239,62,254,134,182,107,
218,3,196,205,223,45,169,219,133,22,51,226,193,128,70,198,0,155,41,251,26,217,69,11,
192,46,100,121,183,94,219,239,81,97,15,125,240,135,104,70,137,51,253,241,163,219,4,46,
25,158,103,119,56,199,85,86,74,18,63,137,199,45,181,214,253,13,244,17,78,234,240,161,
217,29,56,209,234,107,4,184,218,252,23,71,109,218,83,77,239,149,133,218,23,58,197,53,
25,10,39,220,163,181,183,194,52,218,159,96,247,118,28,109,117,174,227,156,157,156,152,112,
185,66,152,228,33,136,130,174,158,122,28,119,222,199,198,82,231,77,27,34,19,78,145,137,
99,203,40,191,119,227,57,80,250,132,86,207,89,230,55,138,15,186,177,181,194,25,224,32,
36,191,128,58,68,129,251,103,179,30,238,66,249,191,198,150,181,50,125,72,171,235,236,73,
10,82,77,232,215,206,54,180,124,75,155,138,195,59,153,18,189,110,101,2,51,255,225,86,
95,219,253,237,253,240,24,184,215,24,58,5,190,34,223,246,167,67,233,244,187,53,194,63,
16,8,177,159,108,240,207,101,232,129,151,149,149,173,161,123,84,49,204,91,85,147,69,1,
149,181,223,88,32,187,117,221,37,27,182,173,189,36,231,7,207,35,45,202,190,169,134,102,
244,59,128,95,169,118,136,223,41,139,216,86,55,153,106,243,152,68,57,48,34,248,168,23,
13,250,87,247,33,77,80,249,112,193,4,167,80,71,216,176,134,130,223,118,249,43,83,56,
155,115,175,77,149,10,199,165,59,187,75,20,255,168,220,49,184,91,55,8,215,59,101,61,
139,92,227,43,43,87,127,5,252,57,52,109,211,204,129,171,24,235,238,148,246,154,52,60,
134,112,206,195,36,22,147,197,62,162,243,56,10,90,150,195,199,94,66,8,201,83,114,78,
145,199,145,91,215,38,134,70,34,245,248,81,204,205,36,50,221,245,157,153,1,67,33,61,
1,61,236,249,86,75,71,208,169,150,79,47,69,166,122,140,145,246,224,30,63,27,111,74,
2,71,174,219,34,140,111,53,55,45,60,49,10,189,148,251,70,212,179,157,185,169,180,66,
71,45,90,76,58,160,97,34,40,62,179,84,20,137,116,128,126,132,4,77,78,47,10,255,
188,65,15,60,48,8,90,82,200,24,254,83,52,8,59,170,75,95,93,206,162,103,244,22,
153,87,243,160,229,15,33,87,201,127,40,171,141,55,184,48,241,179,29,168,123,57,0,91,
229,76,82,160,204,41,87,181,35,159,193,19,233,193,221,241,32,236,253,213,180,30,9,190,
113,184,61,82,63,145,37,66,243,18,130,162,33,220,42,112,200,161,177,154,189,169,57,57,
100,123,170,174,48,172,84,163,98,172,114,229,187,243,168,176,244,89,140,218,21,200,81,111,
167,6,81,208,118,72,213,103,246,126,212,159,136,196,250,86,64,62,155,162,212,59,226,143,
158,232,167,239,194,229,197,28,89,79,223,175,174,44,154,119,116,119,253,190,139,57,235,132,
187,182,131,5,8,122,224,147,26,151,203,232,66,102,84,18,63,78,129,0,26,93,60,95,
194,217,67,34,239,82,56,23,185,239,15,172,192,100,107,195,184,69,153,252,8,91,42,68,
15,66,237,143,167,57,36,249,9,44,236,91,140,31,203,105,127,81,146,27,130,152,186,149,
220,203,54,97,85,6,71,97,99,173,38,206,2,89,252,231,10,252,247,69,191,29,96,15,
82,69,142,97,31,157,4,168,184,144,60,158,108,214,68,164,97,46,168,74,60,36,71,230,
225,246,192,10,50,12,190,68,20,102,97,155,24,169,147,113,115,222,206,93,92,54,32,88,
164,126,195,199,171,154,143,175,237,45,25,219,229,233,188,28,103,152,133,68,38,17,93,204,
61,227,197,81,235,110,183,81,48,1,241,184,49,117,196,81,14,170,29,255,251,181,30,155,
222,78,90,239,124,103,212,64,188,11,48,124,78,244,181,135,98,
};

/* tube40: 3870 bytes */
static const uint8_t lva_tube40[3870] = {
76,86,65,49,2,32,40,0,40,0,24,0,83,0,32,0,8,0,0,1,30,15,0,0,
0,0,0,0,138,250,138,123,0,0,0,0,203,199,183,16,212,203,181,29,207,209,189,45,
116,135,73,85,214,211,190,68,114,137,75,122,213,214,187,93,108,129,13,255,123,146,82,195,
200,212,191,129,106,134,43,254,105,167,67,254,168,214,185,166,242,213,182,163,161,160,80,253,
106,191,101,254,168,214,188,198,80,222,136,255,247,214,178,203,113,216,142,255,198,189,120,255,
184,215,190,225,145,219,160,254,110,241,162,255,247,216,177,235,181,227,185,254,153,251,180,255,
146,251,201,255,138,244,223,255,252,218,172,255,254,233,190,255,155,214,72,44,0,198,0,147,
84,132,182,195,155,15,157,44,176,122,143,182,5,71,102,32,252,95,91,242,161,190,60,48,
173,45,63,91,239,159,177,129,190,113,114,20,103,208,25,57,86,252,10,108,97,75,33,20,
104,21,253,248,137,87,191,145,80,130,168,109,196,110,112,99,115,121,220,70,196,49,187,130,
150,118,82,201,127,80,162,83,112,113,139,169,48,4,228,75,105,251,138,15,162,63,54,115,
180,205,165,192,193,65,19,139,114,17,66,95,238,115,98,230,226,216,151,72,153,179,137,236,
51,72,56,178,139,0,75,165,201,170,208,229,67,126,231,110,221,128,63,38,8,218,166,14,
187,34,202,227,189,149,212,206,91,175,179,218,168,39,212,80,192,30,163,130,169,194,152,147,
151,8,82,23,209,8,205,38,117,190,254,42,107,210,105,245,182,185,52,63,43,188,189,150,
16,137,237,55,101,180,136,137,9,253,99,122,34,98,109,26,48,135,18,56,39,30,246,107,
188,12,245,120,60,16,182,231,234,60,89,102,12,34,61,97,132,165,206,85,45,137,129,4,
85,113,99,18,75,219,193,29,154,140,241,63,235,46,18,245,31,18,239,243,92,151,80,232,
4,9,168,234,244,67,142,55,239,235,22,190,75,248,165,229,174,166,61,230,19,16,39,24,
173,202,92,207,178,175,5,210,61,31,240,162,19,104,130,164,98,170,76,28,179,179,143,160,
168,54,158,101,199,31,202,185,237,134,183,118,54,102,220,158,144,114,106,224,73,138,73,253,
236,29,106,39,56,94,168,182,83,156,13,108,205,43,11,187,25,238,253,18,151,141,214,62,
180,102,28,243,137,10,125,127,40,74,133,163,170,167,222,52,253,199,89,245,143,146,193,214,
23,135,178,132,16,66,102,129,243,69,71,123,217,218,247,203,238,39,239,121,41,187,59,139,
90,58,160,80,86,81,44,26,147,131,26,1,49,131,166,195,102,58,219,48,128,221,243,19,
250,58,63,132,191,126,140,53,100,57,47,123,238,48,74,5,251,217,164,96,37,131,64,72,
50,59,106,209,115,254,168,54,139,26,84,27,122,78,213,176,102,239,38,12,102,79,76,93,
37,68,236,255,17,228,79,228,212,108,43,223,74,218,85,212,238,3,70,26,31,182,163,121,
115,113,8,174,244,65,29,244,40,228,7,83,238,185,213,231,245,136,68,1,82,112,237,4,
55,153,155,64,187,8,87,147,44,187,48,187,217,13,64,208,102,144,61,125,71,103,242,103,
113,150,223,182,7,246,34,218,139,162,45,24,157,20,81,154,193,236,62,209,246,143,83,97,
88,214,228,120,118,0,40,76,138,203,228,43,67,111,18,124,66,96,69,100,133,50,208,156,
45,35,2,108,1,140,100,135,223,51,111,39,143,66,73,117,41,75,170,184,170,159,131,30,
78,64,171,129,142,182,218,73,144,250,208,144,231,242,92,118,100,72,155,6,68,79,11,251,
213,85,120,201,97,22,171,100,253,160,34,104,64,143,1,245,141,31,203,164,15,221,149,89,
248,26,21,167,134,75,191,196,22,76,64,156,18,165,155,55,226,158,128,113,91,162,126,171,
207,205,103,225,209,138,248,108,124,244,191,191,156,8,156,175,76,171,152,3,47,167,73,198,
74,67,12,185,156,216,66,160,156,65,15,205,219,6,214,77,6,181,179,170,87,234,69,75,
215,7,4,139,234,224,68,206,29,137,178,144,6,178,68,218,240,227,78,68,87,122,55,5,
124,54,19,247,119,161,9,23,206,43,106,2,95,248,124,115,104,47,241,238,12,230,138,9,
92,115,27,99,65,131,34,65,46,219,66,130,110,167,106,208,86,46,136,216,191,246,104,139,
108,12,73,111,118,176,24,220,64,86,64,164,28,113,174,21,209,11,44,79,216,39,143,41,
159,39,117,189,192,137,238,201,83,102,181,60,207,22,144,145,191,228,151,54,146,145,120,132,
137,176,226,123,164,53,207,97,153,172,47,72,81,0,77,83,68,91,126,201,84,201,112,246,
78,88,149,227,16,186,109,109,2,228,133,46,100,100,68,79,221,39,244,139,231,208,33,40,
34,149,236,45,233,30,172,72,190,68,219,197,165,10,173,240,32,176,129,170,184,89,182,187,
234,198,107,35,139,17,184,150,185,225,33,54,174,138,238,38,231,158,91,29,240,150,193,97,
116,51,153,89,142,131,116,202,163,177,71,196,221,1,24,146,76,172,26,177,243,24,236,179,
222,32,50,205,210,163,23,137,160,215,90,25,199,128,0,107,47,193,178,199,185,203,126,208,
100,188,183,142,181,52,178,170,148,110,141,61,148,251,181,21,131,134,232,82,70,139,98,223,
72,141,112,187,64,243,70,240,247,220,149,218,173,219,218,19,123,15,24,82,51,65,123,176,
154,121,168,13,220,67,241,141,235,255,224,91,255,20,124,210,66,220,237,72,53,76,128,99,
163,98,133,224,151,244,216,26,38,159,33,102,173,227,254,188,2,85,119,57,62,11,114,98,
139,182,137,118,154,181,107,53,47,95,201,123,55,83,114,6,31,160,249,0,108,104,1,70,
234,121,72,91,46,199,251,110,237,180,55,218,108,180,156,104,47,123,128,152,187,155,157,32,
187,150,103,34,199,139,36,40,121,96,129,126,184,122,169,223,39,238,88,37,53,246,26,193,
244,145,77,132,200,93,130,90,143,159,223,80,162,146,200,169,94,211,37,228,55,29,230,153,
117,134,166,177,102,113,187,178,60,138,228,190,172,179,58,109,45,75,60,227,177,192,49,206,
202,226,4,139,40,160,233,79,59,205,45,223,50,81,83,140,2,75,155,25,250,134,25,139,
62,215,233,213,217,53,82,250,172,140,104,131,117,238,200,160,35,10,188,97,227,70,93,12,
52,48,150,211,252,170,123,113,161,116,84,41,100,174,186,105,84,198,39,243,178,10,238,140,
11,8,40,46,176,84,22,222,133,15,67,75,224,160,46,183,166,105,58,59,94,27,35,7,
175,49,123,224,91,83,158,194,242,155,51,87,224,160,167,170,225,98,34,37,222,224,166,160,
26,14,158,202,218,142,230,60,204,130,102,241,216,145,124,76,76,15,149,218,20,224,151,155,
151,11,100,27,242,58,203,177,99,17,228,137,80,41,14,251,2,221,127,160,28,205,241,55,
115,247,223,98,246,100,178,38,246,10,197,202,49,201,249,167,95,253,113,163,82,239,38,158,
236,249,166,122,138,255,62,209,218,133,198,77,71,233,45,130,98,246,176,170,213,63,28,195,
58,49,107,233,133,188,188,77,132,139,41,253,31,127,54,56,23,141,178,235,94,146,67,203,
181,58,0,123,187,144,206,58,101,142,5,62,227,117,32,189,229,26,169,231,3,123,26,227,
212,133,219,56,36,163,74,121,14,202,23,179,250,161,132,177,82,223,84,80,109,103,241,79,
175,166,24,37,126,43,171,255,202,66,41,4,134,234,190,177,249,26,246,42,20,3,207,149,
254,254,227,209,20,17,59,218,232,180,43,248,54,27,21,246,0,74,244,46,150,231,194,125,
226,18,227,197,232,81,12,165,167,148,189,23,164,89,224,236,128,149,139,207,169,181,113,211,
23,196,181,124,67,189,5,80,205,190,144,0,165,223,88,73,167,103,194,115,30,241,171,48,
108,14,5,215,138,24,207,247,247,217,239,213,239,217,254,139,3,161,149,147,130,80,3,33,
12,1,236,227,244,25,220,42,10,195,96,58,75,233,60,217,13,56,28,217,137,145,106,238,
224,37,57,68,5,98,1,108,86,30,241,139,21,95,67,169,218,42,82,160,113,28,187,168,
120,113,134,248,48,105,143,178,103,179,241,254,177,148,90,133,216,93,81,218,45,66,192,76,
103,188,154,97,37,227,137,66,50,4,109,191,129,145,23,108,147,5,24,140,31,44,148,175,
148,172,73,109,44,59,93,70,32,61,216,31,3,114,160,84,170,213,69,104,1,52,198,143,
165,127,137,218,176,62,95,201,171,44,128,134,235,86,180,183,144,250,140,199,43,95,51,38,
110,160,152,132,165,254,171,125,119,109,204,170,145,115,171,100,56,220,176,145,45,138,94,97,
170,10,91,66,153,227,193,127,14,200,244,19,85,157,225,134,137,44,36,130,2,88,117,56,
150,85,86,84,195,123,58,104,230,162,241,236,190,133,87,9,78,212,192,17,171,218,205,163,
167,87,155,86,205,157,76,111,38,122,148,102,67,146,226,229,16,158,9,148,109,209,168,71,
194,99,43,158,159,248,156,23,202,240,78,86,101,168,82,251,250,248,38,177,98,98,38,232,
82,56,11,41,150,108,253,41,107,188,216,216,226,83,254,9,213,251,112,106,81,200,153,104,
253,31,196,4,166,174,68,79,62,5,8,203,249,82,254,60,118,134,25,248,147,143,183,68,
191,15,232,86,113,176,233,162,127,71,123,51,8,92,16,204,8,101,116,120,185,139,240,165,
117,101,174,0,179,82,123,213,116,33,6,118,246,150,72,47,47,41,84,240,130,84,31,192,
184,160,132,249,6,154,7,2,84,192,224,129,167,81,81,33,34,240,48,109,103,113,34,14,
103,7,4,246,11,13,90,46,182,27,19,253,209,156,252,100,191,116,9,40,68,103,66,205,
2,5,240,121,87,50,83,107,99,200,122,160,60,73,157,190,223,243,229,79,230,141,219,123,
16,39,11,207,115,226,213,49,60,210,87,230,65,53,166,142,26,183,50,13,134,77,156,15,
128,130,31,237,181,234,198,147,180,234,23,112,200,122,151,196,84,0,154,244,75,104,170,231,
60,57,157,79,151,236,228,129,102,188,211,139,40,23,220,187,1,86,223,61,28,9,25,179,
251,120,90,101,211,123,39,19,131,173,202,227,58,90,84,161,93,38,251,30,57,200,142,56,
149,40,58,85,131,190,123,24,128,136,132,94,133,154,6,177,118,214,105,1,31,115,235,127,
11,117,100,185,182,0,177,214,243,206,34,54,179,225,122,177,173,94,131,86,217,165,140,17,
28,145,234,0,6,201,116,148,62,77,107,173,181,109,79,214,94,207,104,239,45,39,82,29,
70,131,229,220,245,9,49,223,108,238,251,203,21,32,216,183,51,182,95,55,199,170,120,42,
58,41,74,153,182,228,56,250,143,159,92,56,216,252,132,113,148,238,244,237,75,231,117,170,
194,122,151,165,21,43,18,127,252,58,217,133,237,214,228,0,64,240,195,77,14,6,234,3,
1,127,111,75,16,50,218,166,183,3,50,102,167,25,24,72,158,85,140,52,244,222,21,7,
133,42,144,160,205,200,36,110,230,50,145,223,7,46,31,144,54,77,52,234,209,109,166,209,
40,108,166,82,215,232,238,212,203,76,225,144,81,230,136,116,11,242,134,76,22,246,177,67,
191,196,80,145,248,21,212,33,195,79,186,149,50,2,54,72,184,207,147,148,95,99,179,163,
100,187,69,140,127,124,44,37,39,133,255,238,112,33,11,168,67,129,68,29,235,108,136,110,
152,85,10,72,203,4,175,85,192,38,5,146,166,0,56,97,30,67,238,246,241,142,37,242,
20,179,122,135,239,113,39,3,194,11,155,44,209,216,16,148,225,49,11,230,7,184,40,160,
29,145,125,136,20,178,121,102,123,191,49,35,192,122,61,199,55,193,209,7,243,202,122,5,
52,24,57,24,109,245,219,157,178,13,200,227,189,199,41,118,151,246,57,90,139,40,75,128,
126,129,80,231,68,4,215,27,249,175,154,235,8,119,217,26,243,150,153,216,33,7,190,18,
17,27,86,134,137,241,251,15,66,20,209,82,58,227,66,11,51,125,41,109,134,75,52,113,
61,135,69,43,18,244,11,253,41,79,10,112,89,79,174,113,235,37,152,215,136,39,10,166,
182,220,139,26,172,195,154,33,144,181,183,86,105,120,254,204,46,1,235,98,217,57,22,254,
221,255,148,18,152,20,232,216,157,77,168,244,191,179,230,202,188,51,191,61,130,38,9,183,
117,173,33,16,61,193,123,20,236,205,210,172,68,244,243,19,28,246,135,134,59,152,213,142,
185,203,1,134,81,89,51,151,86,43,214,160,186,251,197,75,176,66,114,142,17,211,249,61,
28,64,91,212,93,9,58,122,13,145,238,205,138,139,58,85,127,24,221,153,46,170,87,125,
148,236,80,240,231,214,133,30,44,252,63,39,73,95,45,164,25,207,120,192,94,213,108,160,
54,223,200,152,108,254,255,173,120,60,25,129,185,228,110,88,158,186,221,148,54,89,115,147,
127,115,199,235,185,54,7,143,47,8,86,7,165,178,153,220,139,150,34,154,147,252,47,200,
132,220,27,43,141,6,178,187,116,43,159,143,49,67,118,25,34,186,167,92,183,114,247,106,
251,140,180,240,227,188,144,175,30,130,170,172,172,227,6,72,113,189,53,129,174,235,210,58,
188,190,203,87,215,166,38,178,6,44,164,234,52,107,180,65,1,168,164,222,118,90,50,160,
107,7,179,78,131,32,253,15,229,190,57,188,205,28,25,248,237,236,141,163,131,205,55,226,
134,251,195,39,37,210,234,189,208,169,159,217,115,113,21,163,112,161,183,150,180,137,132,64,
174,68,185,227,167,173,174,55,34,176,202,208,108,17,96,78,9,112,249,219,120,102,101,162,
213,237,48,165,247,17,54,56,121,66,157,19,224,15,141,213,140,55,162,177,2,63,6,195,
49,130,243,36,43,1,152,7,114,188,114,176,254,20,147,174,47,12,166,41,46,236,175,242,
88,113,56,208,247,228,173,253,74,181,106,61,43,209,196,145,175,201,153,146,210,202,210,151,
171,31,71,54,30,17,133,71,203,168,66,233,98,157,21,21,245,249,110,171,189,189,48,226,
232,208,227,224,47,30,235,251,152,139,251,232,15,3,103,33,175,156,159,53,199,131,28,157,
162,255,160,48,159,98,128,222,0,29,234,19,7,224,246,54,196,162,29,251,164,14,147,195,
91,3,229,75,194,210,53,16,24,100,203,88,164,67,93,207,115,103,64,246,114,161,33,192,
135,179,154,254,224,26,7,71,123,49,117,74,75,218,73,139,106,192,233,117,142,243,249,96,
170,214,184,209,17,241,49,114,155,123,12,250,152,179,210,6,131,178,95,126,180,136,144,55,
172,33,132,174,153,246,165,13,188,121,56,188,23,132,114,240,174,230,157,244,246,38,87,68,
44,75,148,156,233,18,176,147,31,205,147,12,5,112,168,74,158,83,110,130,91,82,248,254,
223,136,90,251,26,218,83,111,24,69,3,181,196,251,222,42,160,5,47,166,70,227,216,93,
102,116,39,80,219,154,96,71,180,211,152,229,167,2,14,75,100,6,210,185,2,230,183,49,
105,173,45,235,204,255,174,225,58,76,162,40,218,210,112,68,8,12,33,244,80,178,199,153,
44,47,37,252,79,117,255,193,186,7,172,3,135,238,97,99,168,138,26,250,101,188,77,179,
112,71,152,213,141,80,102,190,82,133,20,55,90,77,150,47,208,215,247,158,97,83,90,186,
174,48,153,170,244,115,36,58,8,218,209,149,4,108,242,134,166,203,100,213,239,31,168,210,
89,144,91,60,253,12,156,200,89,56,34,84,67,76,196,16,74,31,49,192,19,226,68,35,
8,200,44,114,141,22,68,55,60,156,16,77,204,24,221,149,166,121,6,223,253,190,23,35,
232,151,224,171,140,193,237,32,229,0,70,33,128,2,152,48,55,114,116,9,128,130,30,94,
84,45,94,129,108,12,74,3,193,172,221,81,95,32,156,52,213,219,8,10,211,247,105,131,
177,147,90,60,110,197,252,222,37,27,55,96,45,14,93,26,221,132,118,55,119,43,6,158,
121,123,99,145,127,76,35,159,105,186,56,109,89,146,39,170,115,253,98,187,153,75,89,40,
96,254,110,220,216,197,234,195,172,25,189,92,128,237,80,12,198,248,7,201,220,146,88,253,
184,250,4,184,249,178,51,21,122,99,149,226,120,152,106,89,178,81,43,25,134,233,13,169,
4,7,22,126,220,145,156,102,254,233,166,98,123,161,87,76,64,134,100,230,105,21,98,101,
72,187,193,162,57,153,110,0,146,178,236,143,206,86,52,114,130,203,236,124,28,211,183,199,
88,236,206,158,30,187,114,146,59,140,120,216,41,152,239,186,53,180,148,39,60,193,12,117,
156,97,224,58,29,199,83,86,45,126,117,221,240,93,162,126,107,236,223,101,146,239,118,46,
243,51,80,70,55,102,151,9,3,109,145,90,203,144,30,64,154,56,19,5,51,180,161,236,
159,75,149,204,145,155,153,201,0,100,201,243,124,194,16,63,81,50,176,183,98,225,227,212,
234,243,234,162,182,98,1,25,68,97,137,139,70,42,211,24,96,144,250,223,242,152,7,231,
175,15,209,147,49,85,
};

/* fish10: 281 bytes */
static const uint8_t lva_fish10[281] = {
76,86,65,49,2,32,10,0,10,0,24,0,83,0,16,0,16,0,0,1,25,1,0,0,
0,0,0,0,105,105,208,202,0,0,0,0,39,35,32,20,52,46,41,46,75,67,60,90,
75,67,60,139,92,83,75,171,115,109,103,131,84,76,75,213,75,67,62,250,94,84,75,253,
141,132,124,166,112,101,91,222,136,127,118,186,122,109,97,254,146,130,114,255,168,154,139,255,
214,114,9,3,47,231,16,64,56,64,79,129,88,194,46,8,0,49,176,227,186,112,5,24,
151,112,86,59,84,147,87,83,230,139,20,124,94,146,205,11,103,182,141,28,156,33,177,21,
206,11,168,156,190,35,197,94,70,235,1,133,110,198,88,177,253,122,14,166,145,71,173,192,
113,189,147,88,248,217,251,81,91,61,205,132,59,196,3,165,14,96,78,78,180,209,230,13,
154,180,241,37,132,221,103,184,252,18,232,72,174,135,84,152,69,83,144,73,184,58,251,240,
116,27,252,1,107,7,243,62,138,95,162,129,136,198,147,36,27,231,237,213,211,196,134,207,
160,8,167,210,22,0,199,204,29,150,101,35,236,45,52,28,64,29,53,227,240,199,5,187,
39,225,170,32,187,36,203,79,50,154,252,36,14,218,116,217,132,
};

/* fish16: 548 bytes */
static const uint8_t lva_fish16[548] = {
76,86,65,49,2,32,16,0,16,0,24,0,83,0,16,0,8,0,0,1,36,2,0,0,
0,0,0,0,209,115,93,107,0,0,0,0,28,25,22,24,41,36,32,52,49,43,39,79,
66,59,54,114,73,66,59,153,61,55,50,210,65,58,57,251,96,88,82,174,91,82,75,218,
91,82,75,254,119,105,91,255,150,141,133,208,142,126,111,254,159,145,130,254,184,171,159,255,
212,157,148,9,209,191,43,179,12,232,139,115,66,52,119,74,28,249,39,75,68,102,178,240,
52,47,139,221,213,114,9,166,218,66,97,35,98,46,25,89,180,237,91,183,198,110,96,190,
0,1,8,125,153,23,91,19,104,35,23,194,172,149,141,235,12,61,199,45,23,210,168,218,
105,99,243,29,66,13,35,126,82,182,125,113,44,41,178,56,222,20,127,80,90,168,67,9,
196,113,192,18,243,131,151,25,56,215,210,222,29,189,132,127,67,243,129,204,55,144,7,133,
27,227,217,93,133,122,83,186,194,136,215,124,107,166,0,0,148,114,228,182,26,180,198,226,
125,129,27,1,178,213,187,35,203,130,184,19,129,195,56,182,166,113,19,150,59,16,168,14,
178,106,90,159,103,170,115,158,40,232,30,21,186,223,69,236,155,17,55,45,252,61,233,86,
138,191,118,110,251,229,153,229,165,194,237,146,54,42,172,71,228,168,78,66,73,219,123,176,
192,123,109,61,247,93,41,14,93,29,112,247,124,100,120,60,11,79,207,242,244,178,173,160,
78,191,136,22,243,119,8,207,216,160,60,226,200,130,70,84,45,195,141,231,91,54,207,18,
7,25,155,202,219,195,72,84,255,152,196,26,134,155,57,104,47,71,224,62,140,243,50,0,
49,234,14,102,92,149,63,78,49,210,53,52,109,157,233,29,198,125,64,121,88,204,139,150,
95,102,246,160,111,149,44,165,218,169,254,68,208,107,107,33,136,102,122,235,0,69,139,159,
85,193,206,242,42,13,215,209,115,116,111,192,1,126,55,171,121,75,156,213,139,61,129,99,
100,217,226,64,160,234,168,236,36,25,120,197,240,125,5,74,119,160,188,54,45,173,68,14,
123,218,101,241,195,163,93,116,115,242,68,224,242,101,219,120,125,223,211,211,179,200,187,50,
92,23,63,35,41,34,227,100,202,2,242,210,67,224,193,96,107,153,247,206,6,161,179,178,
57,118,177,89,42,89,192,168,196,159,71,56,196,144,152,126,45,110,79,36,
};

/* fish24: 1010 bytes */
static const uint8_t lva_fish24[1010] = {
76,86,65,49,2,32,24,0,24,0,24,0,83,0,16,0,8,0,0,1,242,3,0,0,
0,0,0,0,97,128,204,129,0,0,0,0,22,19,16,24,32,28,25,57,46,41,36,100,
63,56,50,139,64,57,52,180,55,49,45,248,45,45,104,255,88,79,73,201,77,68,61,253,
99,88,79,254,141,100,38,255,122,108,97,254,147,131,116,255,173,160,147,255,203,191,179,255,
210,197,194,207,231,24,19,138,75,42,242,238,195,64,132,82,186,241,5,74,17,221,223,223,
254,142,137,55,169,227,248,103,17,112,125,247,226,201,187,228,100,126,10,161,209,128,166,165,
243,157,49,36,204,137,252,29,41,202,40,121,0,235,192,255,122,42,244,77,179,175,251,61,
238,110,191,8,192,123,64,37,130,140,112,239,231,166,122,55,136,217,116,219,202,124,51,203,
20,168,253,155,8,208,115,219,103,82,42,159,53,119,135,50,113,23,62,56,7,52,90,193,
56,29,147,225,205,8,86,238,167,148,53,221,69,19,32,153,86,164,64,10,199,122,215,71,
94,190,15,57,184,159,122,87,19,152,205,55,25,100,69,254,213,153,188,51,123,253,95,114,
197,33,206,109,31,189,13,41,40,86,96,155,27,215,114,235,130,231,191,75,140,19,2,32,
92,237,134,145,54,115,85,63,11,102,95,51,24,90,88,35,181,47,212,50,200,180,102,187,
153,139,32,196,230,124,141,97,211,86,220,31,119,244,87,93,159,85,172,93,217,189,171,20,
43,205,180,212,47,122,171,31,194,109,187,95,58,35,245,4,189,105,237,168,207,134,251,94,
97,139,226,173,136,234,160,97,194,75,15,191,151,225,50,243,232,171,17,203,59,127,164,218,
75,186,48,165,189,155,76,180,223,93,219,218,147,93,205,54,126,44,147,20,209,172,162,180,
198,65,5,41,248,223,168,97,51,248,34,109,86,225,218,114,225,119,99,242,28,79,21,127,
6,159,99,238,132,245,253,51,32,81,252,195,155,193,56,183,251,83,121,54,175,145,10,104,
141,30,33,37,181,247,19,53,53,240,208,236,227,38,14,219,212,26,249,37,52,75,59,3,
226,84,245,250,70,169,73,105,14,112,35,2,79,94,23,228,242,48,243,44,142,201,214,91,
143,50,4,159,61,10,121,242,242,211,207,247,244,183,248,55,83,250,75,49,69,22,8,169,
112,172,136,252,136,108,170,111,224,128,121,48,69,239,115,79,144,145,144,152,200,183,27,205,
205,186,199,217,176,37,94,83,14,126,241,190,198,72,189,27,228,226,148,178,87,180,93,182,
85,105,4,151,196,133,220,62,54,127,24,133,11,17,218,79,190,111,54,121,115,194,124,163,
174,155,108,225,193,192,230,120,179,253,44,57,137,29,191,76,91,233,232,30,246,126,204,237,
98,199,102,53,200,167,31,11,5,147,16,246,30,111,31,12,37,65,32,130,56,212,112,225,
37,106,1,54,165,43,198,110,51,141,58,89,153,61,66,94,53,172,71,203,82,18,116,214,
194,253,31,75,114,161,58,26,47,101,145,48,35,16,158,73,122,139,253,211,36,45,202,15,
131,201,108,90,48,195,181,130,4,129,95,169,234,64,157,124,144,133,216,133,60,83,214,169,
188,81,57,83,130,115,29,16,104,220,23,225,42,246,60,55,194,81,218,142,175,220,192,49,
1,215,213,27,83,129,115,193,134,7,213,0,62,66,93,204,184,250,25,225,6,141,204,72,
68,235,169,247,34,26,88,195,190,91,149,199,72,44,43,120,60,206,95,59,248,70,150,118,
231,120,64,35,80,33,45,194,79,27,72,40,215,160,253,91,101,77,235,74,30,210,186,11,
3,186,84,200,123,136,221,95,35,8,211,67,159,248,229,170,1,11,161,110,92,249,242,147,
190,110,188,14,86,179,229,199,86,252,233,189,216,126,176,11,131,51,10,43,117,251,60,208,
197,226,200,81,240,251,119,189,13,214,56,145,164,229,126,156,151,20,210,88,242,59,175,209,
211,184,81,47,114,113,165,44,18,255,161,161,140,47,104,115,106,140,8,197,35,100,26,199,
115,221,232,148,145,50,177,63,45,232,152,66,212,104,246,160,34,18,28,73,70,241,51,23,
188,141,134,30,84,190,89,224,8,0,222,204,92,221,230,46,121,30,207,21,16,227,18,223,
95,180,83,156,110,142,136,213,252,46,244,233,33,115,171,15,24,91,52,144,169,122,253,53,
12,141,107,5,36,115,215,213,69,159,157,224,39,209,23,251,141,213,81,210,95,244,105,141,
37,137,
};

/* fish32: 1612 bytes */
static const uint8_t lva_fish32[1612] = {
76,86,65,49,2,32,32,0,32,0,24,0,83,0,16,0,8,0,0,1,76,6,0,0,
0,0,0,0,25,152,112,155,0,0,0,0,20,18,16,31,35,31,28,78,45,40,36,127,
58,52,47,169,46,40,38,252,73,65,59,206,70,62,55,253,60,61,134,255,95,84,74,253,
143,103,45,255,115,102,90,255,136,122,107,255,161,147,132,255,187,173,158,255,214,203,192,255,
210,110,44,34,166,226,247,171,179,73,75,227,36,198,183,217,223,94,24,194,31,233,57,168,
13,69,207,65,187,36,77,226,30,189,145,74,146,17,120,82,85,164,95,229,198,97,108,24,
86,65,122,242,81,217,239,141,65,87,174,215,73,57,194,156,18,244,61,178,239,33,119,149,
187,55,30,97,211,157,31,44,26,159,162,248,145,12,210,245,84,118,56,78,239,98,202,200,
246,222,17,105,192,82,233,63,191,96,253,145,102,218,132,34,132,162,109,18,85,63,40,142,
55,118,22,83,80,31,130,129,156,160,210,21,169,17,71,30,107,70,151,125,239,162,56,1,
225,242,63,19,135,70,63,202,41,238,90,131,235,108,171,246,179,14,195,123,121,105,225,49,
115,37,185,81,82,117,189,182,100,38,193,159,46,193,48,96,254,216,28,185,65,215,224,83,
232,117,146,118,145,161,26,34,27,75,183,171,211,250,110,161,24,18,116,193,42,202,197,127,
139,131,137,85,247,196,58,54,30,53,72,75,116,112,166,89,32,99,160,135,225,251,95,181,
2,31,92,68,94,225,23,155,238,196,63,115,69,190,33,171,116,54,105,160,65,96,17,109,
166,195,58,56,199,163,47,124,109,171,148,30,43,181,162,15,125,67,231,124,121,176,69,140,
152,164,218,16,193,173,53,144,57,33,185,242,107,77,87,122,46,127,246,169,25,197,228,51,
125,33,241,116,239,119,109,141,51,46,17,131,189,8,118,11,193,66,38,245,193,116,241,112,
132,116,72,73,37,83,52,12,136,2,91,245,184,189,98,40,62,15,182,95,38,211,251,239,
8,174,195,217,122,38,251,35,126,185,223,94,103,1,254,182,90,80,88,150,122,84,5,195,
144,159,173,189,127,96,29,229,165,47,56,147,43,170,217,133,234,65,239,161,232,246,4,90,
215,34,148,95,189,81,31,178,77,146,153,158,8,60,142,220,44,78,249,221,39,186,5,140,
125,4,161,103,75,113,135,182,186,185,134,236,194,77,23,20,220,184,55,198,143,101,146,97,
57,136,171,1,3,212,63,170,106,230,94,142,43,204,132,106,110,97,2,126,93,111,99,82,
48,169,23,220,129,108,211,43,149,200,48,201,105,202,13,70,90,231,165,210,86,104,183,55,
124,75,198,125,97,101,221,140,238,127,75,122,36,137,48,123,120,67,164,32,71,117,120,252,
140,59,172,213,93,14,114,4,59,202,107,157,58,115,232,101,116,47,40,200,142,71,65,239,
99,72,160,153,198,145,56,121,189,143,131,150,208,193,40,163,193,54,189,32,33,110,24,10,
55,158,191,44,197,60,192,36,29,104,57,237,77,106,4,253,15,55,62,74,153,119,87,2,
119,191,143,9,171,16,136,178,221,134,72,213,170,110,111,108,77,127,36,238,139,106,240,93,
30,38,73,66,123,181,180,186,53,17,81,131,231,20,62,171,208,51,221,21,194,173,8,219,
209,199,93,3,239,79,88,198,171,28,145,174,43,251,110,197,20,204,31,198,244,155,29,22,
73,239,252,214,35,125,129,212,1,157,28,2,196,131,255,208,201,252,166,189,204,133,183,36,
194,70,103,107,237,113,2,152,83,69,189,195,110,214,145,187,40,92,219,194,18,187,128,75,
179,215,220,163,4,1,6,75,88,161,208,204,175,249,195,160,110,123,87,188,3,149,253,3,
187,158,235,138,121,241,229,88,25,160,87,209,40,225,107,54,8,159,173,32,29,215,254,152,
172,149,163,94,151,224,37,109,127,182,133,90,5,148,233,122,186,215,127,211,248,239,126,72,
82,71,219,65,129,123,62,41,107,32,59,46,13,4,187,19,156,225,85,187,250,85,33,220,
240,144,227,195,230,189,161,22,241,95,73,173,97,50,111,94,48,127,233,12,219,184,20,126,
106,149,45,205,197,184,80,42,168,183,32,166,148,77,144,250,57,145,201,137,75,164,42,101,
232,142,81,239,89,179,223,106,142,84,234,242,2,227,123,106,4,69,108,85,255,15,49,230,
74,29,248,33,184,236,30,208,72,216,130,159,110,245,171,24,23,216,116,241,7,189,210,237,
91,188,215,163,35,202,134,161,203,23,219,162,182,229,188,21,211,247,67,166,74,52,80,36,
113,81,236,57,167,234,48,201,235,253,46,252,33,43,86,228,123,145,174,169,53,239,171,21,
69,104,139,250,142,68,31,208,0,165,136,104,201,203,132,4,120,74,1,8,255,77,184,42,
22,196,48,232,242,59,192,189,151,242,21,130,145,208,227,170,254,43,30,122,5,120,138,56,
116,230,172,169,230,46,73,251,147,158,50,242,131,219,225,124,222,253,150,94,75,18,77,16,
26,182,158,60,245,124,26,229,245,187,126,187,195,234,136,225,109,19,160,246,117,197,202,153,
31,142,196,182,214,236,113,231,129,69,177,187,142,141,211,103,153,196,187,235,237,230,199,154,
124,143,155,46,77,145,159,200,191,174,164,55,125,85,163,102,162,153,162,202,234,215,118,100,
41,90,142,80,88,9,76,191,222,236,175,148,86,65,186,0,67,179,52,70,95,249,147,1,
167,108,252,49,133,82,44,246,119,87,121,116,150,165,188,1,116,198,116,133,227,144,67,247,
130,98,72,3,186,28,201,161,74,83,15,133,136,111,103,69,86,51,26,204,27,50,253,231,
194,85,17,50,8,70,116,237,51,254,108,141,46,94,217,122,11,10,164,47,173,187,251,26,
200,78,179,102,180,119,231,208,238,114,245,200,232,254,103,181,14,157,196,245,184,64,169,244,
197,223,183,179,204,33,167,230,3,182,90,144,237,27,56,48,181,165,160,222,50,247,59,223,
7,188,49,205,27,41,143,240,56,218,63,180,178,194,81,245,13,216,47,81,121,31,216,104,
53,29,172,59,93,189,97,23,255,252,152,100,135,230,106,233,124,92,36,168,114,60,156,5,
46,71,81,230,68,15,123,26,184,217,76,179,215,126,247,126,109,162,55,222,107,188,104,137,
148,68,113,159,62,0,86,158,18,174,74,90,96,242,28,114,88,201,13,14,221,153,19,6,
159,95,65,72,235,62,124,75,236,238,36,14,33,134,170,233,184,130,211,144,161,150,71,181,
57,173,88,136,200,101,134,148,113,93,205,53,70,199,161,204,224,183,17,78,133,252,208,16,
213,94,192,114,201,53,81,164,11,28,12,160,56,123,69,15,75,133,174,215,239,128,195,130,
10,179,21,169,112,80,130,67,67,137,198,79,215,8,7,246,90,192,88,23,150,17,222,245,
120,222,105,227,15,225,144,108,142,241,81,39,189,14,209,120,142,14,130,22,25,168,112,93,
201,75,160,186,130,137,91,66,179,45,41,72,29,94,232,116,90,186,164,29,206,126,28,44,
175,100,129,53,164,78,145,68,50,36,130,50,45,199,108,122,117,55,251,177,183,219,14,174,
240,220,235,191,
};

/* fish50: 3234 bytes */
static const uint8_t lva_fish50[3234] = {
76,86,65,49,2,32,50,0,50,0,24,0,83,0,16,0,8,0,0,1,162,12,0,0,
0,0,0,0,141,76,165,76,0,0,0,0,11,9,8,30,22,19,17,83,34,30,27,142,
49,44,40,197,41,35,32,252,68,60,54,253,42,43,115,255,95,84,74,254,166,104,11,255,
69,72,172,255,126,112,99,255,157,142,127,255,203,151,77,255,190,176,161,255,220,210,200,255,
169,13,59,183,142,231,155,104,146,34,123,184,67,91,15,34,207,36,96,40,119,98,60,140,
139,33,177,191,248,230,216,201,137,14,232,166,151,64,171,104,182,203,218,210,21,164,142,70,
180,38,3,109,47,13,105,69,113,23,95,163,245,125,14,119,239,85,100,241,96,41,122,242,
115,233,122,106,114,27,72,217,131,136,27,248,75,102,42,52,125,73,100,203,119,113,163,179,
213,234,146,123,92,91,43,27,117,218,94,209,197,108,114,114,22,110,14,195,20,59,63,78,
72,124,203,19,199,116,119,202,123,87,120,142,53,42,119,223,76,152,36,128,36,118,139,234,
45,95,181,37,13,23,216,253,138,157,109,17,9,164,153,42,60,239,204,39,172,240,38,187,
242,223,40,130,28,127,89,226,96,146,167,31,125,188,61,147,189,227,23,39,218,199,200,81,
71,128,177,208,26,218,37,62,72,219,132,126,59,8,61,25,104,124,70,84,64,201,133,56,
177,161,38,58,65,139,82,62,165,62,241,237,10,162,160,183,248,224,61,147,46,174,68,53,
20,91,161,123,77,218,3,49,160,158,29,223,39,235,68,192,80,69,79,21,128,218,239,192,
175,237,226,104,61,191,190,70,31,73,129,119,241,77,155,71,79,224,104,251,86,110,123,178,
18,50,226,140,150,111,148,145,239,129,44,125,180,93,159,27,145,165,9,136,244,79,223,176,
121,119,118,169,231,220,49,50,120,136,131,140,220,148,141,16,249,79,138,112,229,31,255,107,
53,147,218,224,199,121,121,183,90,47,151,30,143,9,130,80,16,8,148,205,3,246,17,55,
119,166,92,204,3,71,166,160,125,235,43,14,81,248,32,18,20,250,132,210,220,178,209,99,
55,243,21,105,57,180,119,197,8,81,122,253,254,8,248,184,243,100,204,5,209,5,105,177,
16,60,203,159,163,227,181,33,104,165,204,132,147,56,92,255,40,217,86,209,168,203,49,241,
158,148,81,114,155,76,145,150,47,51,196,26,111,95,66,90,126,12,235,153,170,61,117,89,
218,58,165,128,29,26,202,7,8,238,179,53,74,167,97,122,17,109,35,211,236,89,60,29,
199,25,58,170,158,238,170,95,63,211,60,13,123,180,68,89,93,44,54,99,93,234,111,198,
231,248,216,253,195,128,144,158,230,194,84,178,229,12,129,92,154,78,232,24,225,199,181,228,
135,151,110,101,241,70,200,74,191,170,162,73,79,20,113,163,243,27,105,84,26,213,192,132,
131,173,175,60,29,62,87,29,62,225,250,82,44,68,195,43,30,40,90,3,68,201,25,104,
188,83,252,10,114,107,84,31,220,52,166,151,199,76,144,21,95,145,235,211,220,142,229,255,
253,174,160,19,243,36,18,104,199,26,130,45,215,219,237,194,156,180,223,77,48,135,37,65,
133,245,113,158,248,142,98,82,199,181,160,221,68,247,21,202,130,30,124,13,37,105,85,198,
19,182,177,191,134,186,76,137,234,73,220,95,203,203,97,54,108,201,92,14,210,5,59,27,
49,242,158,13,73,78,209,211,168,49,60,108,59,126,208,148,24,224,148,42,8,86,247,76,
217,147,117,84,122,228,75,227,156,206,8,70,249,159,15,185,190,0,216,8,20,100,33,14,
245,215,129,178,38,238,152,135,52,99,29,44,134,93,191,88,129,248,91,160,87,85,205,88,
106,75,183,83,187,33,236,171,242,46,74,83,224,44,166,84,219,76,239,131,84,222,1,223,
12,144,242,48,76,130,202,212,48,252,106,205,10,12,127,82,71,250,116,191,123,176,254,227,
21,139,35,63,172,40,251,52,224,188,60,148,44,89,193,153,6,179,50,136,93,205,15,16,
224,182,150,29,148,50,65,232,183,134,3,63,71,161,4,178,38,239,226,106,50,127,52,8,
75,129,191,249,58,120,90,103,219,86,231,31,126,28,215,208,187,129,231,111,167,17,240,60,
128,248,96,84,88,221,118,162,34,121,180,170,101,47,9,70,210,153,215,65,213,164,224,142,
121,47,121,240,79,184,119,146,113,234,48,134,213,160,213,44,167,133,131,252,43,239,32,85,
216,37,154,238,211,74,151,236,91,46,20,217,223,84,177,173,237,4,130,199,195,209,54,123,
8,31,223,27,97,171,115,150,167,208,3,53,161,6,121,247,213,90,65,217,109,168,61,219,
97,28,105,232,98,231,173,73,197,85,251,59,129,78,96,230,36,57,85,135,251,206,158,226,
168,201,53,193,170,103,182,106,77,207,190,31,197,169,148,81,227,239,149,178,115,53,215,149,
36,251,13,54,170,47,158,234,109,211,192,184,135,163,14,209,79,144,212,155,147,249,158,176,
95,237,63,164,188,244,52,182,15,220,245,43,236,35,252,141,68,52,103,170,244,2,108,54,
215,111,238,113,82,65,215,240,190,197,253,247,150,85,35,107,122,80,219,216,14,248,100,33,
133,223,41,55,249,218,132,69,37,10,128,215,57,166,72,158,43,147,147,51,235,48,87,54,
49,12,58,55,192,112,152,238,23,1,239,175,115,44,169,126,8,183,99,68,1,34,198,145,
102,150,242,22,43,28,197,133,7,244,37,18,40,47,222,187,156,10,71,116,126,99,57,210,
57,179,42,55,174,237,14,239,63,161,189,234,3,70,232,181,45,36,234,89,79,86,212,195,
237,120,143,214,158,53,112,106,139,43,28,6,89,249,240,166,220,227,169,174,95,156,158,212,
12,127,210,96,239,244,237,36,251,113,130,9,155,16,100,63,47,0,24,53,47,90,41,35,
188,204,222,52,23,224,165,72,254,68,225,239,2,131,103,164,90,230,120,131,193,60,232,237,
114,41,76,50,146,159,231,187,221,208,201,212,81,79,225,71,100,79,115,137,238,210,255,122,
204,83,204,77,124,72,169,12,209,212,247,25,209,112,249,67,203,185,63,20,92,35,51,170,
225,232,194,11,77,167,128,93,114,146,200,86,54,206,59,140,206,98,226,222,255,135,248,7,
86,254,51,73,41,18,156,160,144,53,68,32,203,22,90,147,28,218,220,113,64,8,105,33,
140,27,161,8,65,63,238,27,106,242,110,90,202,248,128,225,76,12,86,208,182,159,68,86,
230,82,246,238,168,129,211,63,182,94,186,55,230,78,217,132,76,177,25,61,250,147,164,21,
133,167,56,46,36,129,225,224,82,219,149,214,71,156,229,112,107,33,87,230,78,43,200,31,
64,185,193,153,239,156,214,158,248,242,209,206,204,153,31,56,214,200,19,146,204,249,228,61,
37,19,230,157,225,111,91,69,137,112,101,166,191,177,24,23,231,232,204,187,209,213,182,121,
182,148,129,98,186,84,66,176,144,126,102,170,29,18,10,137,77,53,225,23,36,94,228,121,
162,250,51,18,79,134,110,250,235,222,39,130,234,167,110,110,72,59,186,86,62,155,176,115,
15,225,157,246,34,83,149,30,215,149,229,152,108,11,252,136,137,197,179,21,50,148,228,247,
91,186,36,4,245,252,171,42,48,218,233,17,26,17,214,41,44,61,90,51,240,111,227,4,
244,244,163,56,67,235,92,121,226,252,25,33,132,221,126,35,207,217,95,29,35,69,69,33,
116,97,97,12,146,73,87,67,202,23,78,182,72,157,251,220,183,88,235,131,252,133,69,173,
208,247,246,248,94,69,221,220,204,180,75,58,183,43,25,92,7,126,31,91,63,32,225,177,
16,119,194,13,141,200,237,253,65,165,151,152,55,182,202,210,3,39,22,208,224,32,236,116,
192,118,41,122,115,248,225,172,19,128,140,241,131,188,252,163,116,201,247,186,65,236,225,225,
153,85,128,173,74,165,93,57,158,41,231,24,175,236,91,133,46,128,96,239,120,4,13,132,
128,191,134,160,225,131,139,132,70,117,198,60,210,142,59,197,49,10,148,40,119,81,143,13,
28,76,81,80,1,65,56,251,113,81,33,145,191,212,181,155,75,210,193,239,167,227,121,81,
129,241,172,98,130,136,199,85,237,174,124,95,6,94,81,169,141,66,172,111,78,248,15,160,
132,73,141,138,183,60,153,6,223,62,176,11,195,251,132,128,11,229,98,151,115,124,62,228,
1,28,150,54,233,204,1,58,208,214,156,132,106,64,37,118,232,128,69,111,13,23,88,129,
234,253,28,98,33,218,125,232,2,8,126,3,89,118,4,184,47,45,113,121,30,39,148,21,
168,38,14,48,154,58,127,206,212,11,157,80,52,99,125,40,207,107,78,220,39,168,12,66,
48,252,187,28,151,83,50,179,174,63,211,63,196,162,166,60,66,89,225,217,3,236,36,25,
190,215,13,46,215,221,182,204,83,42,227,52,72,251,221,67,251,178,210,203,124,158,182,240,
3,47,53,177,127,51,143,84,13,95,218,131,245,198,118,167,100,39,100,241,113,65,197,135,
247,177,211,49,157,80,44,65,199,124,143,38,41,207,45,137,39,244,199,220,225,137,0,235,
186,254,181,106,174,180,142,27,220,221,91,216,65,154,80,73,179,235,253,15,89,243,83,185,
42,125,161,251,83,171,41,252,142,192,142,157,66,72,89,112,55,169,43,90,25,253,26,70,
51,212,92,198,22,94,225,135,47,174,154,123,255,45,193,21,99,4,45,249,171,212,132,194,
238,129,11,28,124,114,188,72,187,226,43,128,62,46,167,136,210,100,132,153,236,92,82,51,
147,27,142,212,156,87,84,59,110,161,28,34,167,106,146,192,155,195,85,169,23,226,27,92,
171,93,97,114,75,154,97,130,49,168,233,227,79,24,136,115,18,135,120,178,199,207,197,227,
200,45,171,72,3,210,46,241,80,87,113,81,198,125,115,48,103,54,186,100,245,39,100,1,
237,190,215,247,211,226,46,167,65,25,76,145,62,65,69,77,35,195,160,233,168,100,165,167,
69,161,157,169,1,180,206,238,151,26,40,185,46,200,64,74,53,173,243,31,47,144,30,39,
185,112,249,252,111,195,44,48,79,230,97,60,78,23,83,16,247,53,2,85,201,230,253,205,
21,98,194,194,62,82,126,158,108,21,253,170,164,130,235,113,153,251,108,214,214,38,251,27,
192,128,19,209,205,227,147,87,216,12,218,112,19,66,171,4,177,85,226,154,175,229,206,103,
90,211,40,179,55,9,62,183,82,180,94,90,236,17,128,104,14,0,252,164,124,162,48,190,
235,116,110,177,195,18,50,75,149,94,35,227,103,212,11,98,135,106,106,247,101,222,254,83,
250,159,55,89,125,146,53,115,206,143,74,245,34,188,180,215,36,110,12,131,88,188,112,196,
246,8,52,165,32,193,118,105,138,191,118,252,161,78,225,208,113,219,89,228,64,235,85,132,
54,124,1,225,214,255,69,1,37,39,7,83,137,105,227,195,57,57,147,163,104,24,222,120,
39,204,173,189,176,169,207,98,182,235,230,36,74,254,182,163,225,156,243,69,64,63,174,242,
175,130,235,238,96,101,89,91,205,249,111,207,169,192,41,203,40,101,185,169,250,62,215,52,
157,16,11,165,224,229,90,40,5,129,164,140,159,195,76,244,128,242,136,225,156,122,3,64,
209,219,206,231,208,164,143,88,231,235,37,151,139,80,166,125,239,2,197,199,32,12,157,128,
40,47,235,131,118,25,227,196,167,122,96,254,228,68,254,210,211,58,225,150,254,38,220,186,
20,89,47,8,42,129,175,59,121,189,203,6,70,22,172,74,128,28,218,245,76,139,109,40,
120,45,43,248,157,61,87,22,25,98,247,9,217,228,236,81,75,195,128,169,162,172,192,114,
124,142,142,209,100,25,0,9,12,157,0,140,213,125,137,64,169,194,70,238,196,233,61,116,
123,143,171,68,78,167,239,39,145,1,3,119,192,124,22,41,241,3,100,113,121,41,68,94,
229,104,222,222,19,67,34,228,239,174,147,142,78,244,161,225,124,69,95,31,21,38,214,96,
181,41,9,197,89,15,117,162,51,159,104,117,11,27,233,60,76,247,145,253,153,238,142,153,
20,241,1,55,22,167,31,194,188,109,194,194,141,216,208,220,11,152,245,9,4,188,48,164,
51,19,236,58,188,39,204,142,121,92,134,124,202,233,160,227,219,117,183,26,199,210,183,185,
200,220,221,216,130,242,185,214,211,17,35,163,180,32,122,179,225,59,83,84,141,229,125,236,
124,225,5,119,34,92,73,237,180,209,57,198,0,234,51,133,122,124,132,3,129,125,66,24,
39,126,88,48,196,4,179,167,2,178,88,65,140,27,61,184,220,141,149,131,84,200,221,110,
195,191,13,8,38,75,92,80,36,167,106,241,11,69,70,6,191,75,226,221,176,155,223,42,
23,132,216,23,208,85,211,127,99,32,216,252,217,201,33,215,58,238,254,63,173,32,107,87,
85,104,195,72,89,45,108,16,52,181,175,6,171,252,12,51,68,247,157,127,167,128,113,5,
243,96,157,22,32,251,197,102,248,48,182,128,38,142,192,149,227,70,150,197,219,63,215,208,
221,195,129,181,219,33,179,54,78,121,3,175,99,246,54,75,168,176,23,101,60,142,126,186,
254,128,116,124,252,251,58,160,23,224,222,29,30,121,88,220,47,100,199,227,246,50,213,157,
23,206,179,8,158,188,120,25,99,64,186,55,119,161,160,182,171,3,68,240,64,213,64,126,
236,251,176,131,180,121,156,222,205,203,235,237,183,45,107,15,140,149,235,196,113,95,186,81,
125,32,125,246,32,151,245,221,21,163,169,62,225,63,175,234,199,5,10,194,163,195,165,133,
143,159,222,238,145,200,11,129,151,250,96,118,178,195,110,88,160,66,111,183,120,96,116,45,
90,21,254,244,173,168,61,61,154,138,108,41,243,165,18,16,196,38,26,130,107,227,211,136,
107,74,21,62,188,93,124,101,237,216,184,82,44,235,31,62,76,54,56,5,129,241,164,254,
95,230,137,87,213,61,16,40,172,29,15,248,101,6,62,71,65,177,62,225,54,25,118,209,
51,218,176,186,28,250,248,67,215,112,135,80,115,198,157,255,245,100,137,55,145,91,137,42,
228,45,241,170,101,237,175,246,180,200,103,97,95,255,127,140,79,58,71,102,120,84,90,85,
132,64,109,143,195,38,29,222,20,225,254,112,17,75,244,210,135,3,
};

/* rocket50: 7832 bytes */
static const uint8_t lva_rocket50[7832] = {
76,86,65,49,2,32,50,0,50,0,37,0,83,0,32,0,8,0,0,1,152,30,0,0,
0,0,0,0,238,156,235,93,0,0,0,0,152,135,220,20,142,119,220,46,145,126,220,72,
107,90,232,119,103,43,85,253,196,172,185,97,110,89,232,164,33,75,170,251,139,65,91,249,
86,65,235,212,78,40,249,255,133,59,161,254,219,206,213,128,113,43,249,255,46,98,229,254,
139,103,240,206,103,74,249,255,141,56,252,255,73,123,245,254,142,86,249,255,223,209,216,168,
165,156,171,255,162,131,234,254,246,159,95,255,201,164,140,255,224,212,218,205,188,181,201,254,
251,203,121,255,207,199,215,254,230,210,227,255,239,229,240,255,151,215,119,203,75,152,119,2,
89,151,98,26,19,215,35,96,97,226,146,52,214,65,196,188,78,210,99,50,198,91,232,28,
32,139,173,33,213,198,11,239,68,205,184,159,26,57,245,111,164,126,126,251,56,113,214,36,
247,175,227,87,24,123,98,46,128,48,119,173,200,21,207,125,219,198,104,243,238,117,126,201,
229,149,46,140,44,222,82,224,187,36,169,15,93,128,193,162,17,227,5,61,107,4,35,240,
156,130,110,105,229,29,33,181,47,132,133,216,173,122,19,210,194,200,148,133,12,117,32,95,
53,66,247,220,217,180,6,219,228,224,144,189,114,99,137,48,185,4,77,99,240,225,13,105,
191,215,127,151,130,35,52,51,125,1,109,132,220,253,9,224,134,209,59,136,183,113,19,157,
67,237,212,75,170,181,120,85,138,94,221,96,59,13,125,39,166,32,75,47,125,150,63,128,
167,174,237,202,145,57,214,18,255,59,242,126,94,16,129,222,143,208,186,193,208,233,57,180,
158,65,229,103,173,64,130,216,52,47,70,1,93,112,171,12,24,249,55,170,39,125,8,82,
2,44,233,195,181,243,225,142,137,81,156,92,162,119,236,251,161,8,53,58,86,201,132,88,
176,230,56,226,14,97,42,243,73,118,71,227,0,85,107,166,92,237,117,222,243,55,201,9,
101,88,215,85,64,125,103,12,245,39,188,134,158,73,14,19,235,7,154,108,132,205,215,120,
99,246,37,11,166,164,173,120,16,143,39,95,220,45,64,134,72,49,193,231,36,38,188,209,
124,224,153,212,207,238,132,147,184,106,88,7,75,83,26,44,119,86,174,137,43,193,50,212,
237,224,172,220,37,79,44,200,82,122,191,122,44,137,181,222,79,249,65,118,215,125,135,20,
5,242,107,64,115,242,48,219,210,19,211,212,233,135,54,47,121,3,212,168,234,77,190,164,
78,17,92,158,8,243,34,128,9,72,26,193,125,31,171,159,7,112,193,112,80,45,165,115,
94,4,45,224,108,6,157,57,114,210,52,56,59,39,199,211,33,30,221,160,219,209,92,232,
82,88,6,134,20,222,30,197,229,23,0,202,11,145,122,54,234,76,26,78,120,200,120,71,
154,157,129,102,87,34,105,237,119,135,65,77,153,188,25,231,26,251,175,176,10,204,165,69,
219,198,95,120,222,19,132,246,66,156,196,148,149,39,4,201,238,171,19,204,44,162,57,139,
228,230,55,232,188,57,122,187,118,36,244,159,166,230,61,26,164,189,70,96,94,160,147,199,
43,107,195,93,14,50,4,61,183,40,201,171,202,193,236,8,53,17,159,27,184,206,187,87,
33,200,81,41,215,66,208,66,93,142,249,154,209,130,84,220,39,167,187,235,245,75,41,85,
19,78,182,235,155,255,24,232,155,135,130,45,222,153,82,51,183,208,29,139,20,251,46,58,
72,145,123,29,75,104,154,117,33,163,83,245,40,27,129,113,174,164,246,126,64,80,121,121,
26,2,110,155,132,188,254,109,159,10,100,120,95,184,17,27,28,228,12,168,208,147,41,111,
1,105,252,199,224,177,203,235,184,167,121,153,142,99,177,53,81,53,128,101,241,70,73,233,
17,87,135,244,202,51,151,207,117,234,81,218,235,127,80,133,188,77,225,11,149,168,215,157,
125,20,182,228,179,202,219,100,3,86,170,99,208,150,0,202,204,110,105,159,235,47,101,128,
245,106,0,131,218,132,74,187,89,174,250,12,244,70,71,239,105,243,251,24,101,165,13,41,
18,184,140,13,190,76,68,46,236,106,59,152,88,149,215,66,32,78,153,115,17,165,57,102,
40,151,116,196,107,50,42,208,117,63,37,91,233,51,79,193,218,117,45,39,205,223,20,180,
146,252,121,200,111,12,172,214,163,12,36,121,99,97,24,230,79,120,181,12,236,117,191,113,
104,9,217,200,160,10,180,134,211,111,212,15,128,23,111,255,192,31,239,66,190,56,242,247,
223,159,143,153,79,33,81,99,143,93,74,109,25,12,199,198,242,38,30,133,82,80,144,79,
61,135,118,210,72,42,7,42,117,207,12,19,167,67,59,34,255,151,190,27,42,224,189,79,
97,206,106,93,39,18,246,50,134,92,215,106,119,168,12,93,120,178,65,70,140,14,182,36,
172,119,181,218,91,108,139,88,77,20,69,233,28,251,27,117,147,148,89,183,172,244,70,220,
19,182,5,156,252,97,208,92,161,96,83,15,33,4,223,74,242,124,125,208,154,88,166,226,
49,215,226,227,75,193,138,236,255,56,74,193,252,205,106,65,11,157,42,153,109,25,31,15,
24,186,126,101,156,245,109,29,65,178,242,192,230,110,50,237,138,162,2,254,253,48,114,198,
150,62,112,60,238,57,13,231,252,142,183,43,139,37,38,185,129,29,144,161,144,38,84,211,
132,69,30,104,42,140,45,3,107,179,74,88,242,73,222,189,86,32,92,114,238,216,35,86,
17,154,201,195,74,196,229,89,63,20,24,84,132,141,10,222,144,41,147,104,166,60,69,102,
130,25,126,193,227,9,227,255,109,71,77,51,60,46,96,145,59,240,67,16,240,151,101,149,
253,236,55,212,251,2,200,86,18,117,185,19,63,214,154,49,30,95,215,92,220,145,44,31,
171,155,231,243,42,61,123,87,11,72,142,160,121,217,150,175,96,190,13,248,145,96,150,99,
194,67,223,210,240,14,65,199,68,55,108,9,106,169,190,41,13,88,215,109,174,56,20,113,
203,174,242,238,175,154,145,42,99,107,107,126,67,59,72,128,213,160,136,35,146,113,215,100,
39,184,77,124,92,110,93,75,127,139,240,183,89,100,123,144,40,61,144,79,103,190,14,142,
83,29,148,18,38,184,169,26,106,162,199,75,241,30,224,74,211,58,190,147,120,205,204,127,
172,117,201,129,169,193,68,86,175,117,211,134,142,218,12,47,109,182,117,230,12,42,127,132,
251,231,133,108,182,56,32,134,36,2,83,17,84,171,210,93,189,225,129,51,98,85,232,115,
8,54,189,90,145,151,190,185,64,162,228,234,80,92,147,45,58,51,57,14,176,174,96,171,
247,37,170,111,191,31,241,10,13,193,79,16,192,158,133,179,176,78,162,103,40,233,205,104,
188,244,129,63,48,237,213,199,231,200,156,145,235,9,203,43,32,3,111,13,5,83,28,224,
219,94,191,27,92,47,38,29,110,49,73,82,195,65,86,189,184,83,145,8,108,174,235,135,
34,150,166,242,209,137,10,216,63,217,185,17,32,240,19,27,10,35,235,137,88,181,124,226,
138,38,215,217,203,129,226,179,14,151,41,212,73,89,90,210,79,234,83,54,140,142,200,8,
37,249,64,251,114,10,253,149,244,91,120,56,28,10,97,178,172,131,125,212,11,195,7,37,
138,168,205,90,179,52,165,207,27,72,185,60,249,58,117,87,205,251,69,176,102,163,245,46,
117,251,238,1,83,100,135,12,146,90,49,106,120,243,146,113,158,143,224,75,24,159,57,137,
69,84,229,60,168,232,120,84,155,81,162,193,210,182,69,181,143,75,183,84,187,191,149,95,
229,194,218,53,152,87,143,127,173,38,203,163,62,171,236,19,231,207,143,88,144,93,17,2,
211,49,77,219,231,206,127,5,71,37,69,150,147,165,27,186,150,103,102,76,141,57,53,129,
17,199,4,46,30,157,122,214,187,8,180,243,63,255,237,21,29,134,76,210,60,21,167,94,
42,188,80,186,137,63,2,113,249,24,226,52,163,252,177,226,137,219,161,70,122,130,247,140,
116,36,130,18,119,245,144,3,67,102,188,148,134,216,23,3,102,184,95,29,180,111,12,215,
50,156,109,202,2,223,169,173,248,133,171,107,97,0,92,11,16,39,201,221,159,2,113,17,
105,116,202,124,59,3,130,94,252,174,112,21,31,189,23,245,170,246,239,245,132,234,183,12,
154,61,192,6,208,68,15,208,33,224,70,91,226,185,107,78,27,153,220,233,10,133,250,86,
226,93,83,74,125,230,50,204,172,14,167,71,153,15,212,88,80,151,78,105,129,54,251,125,
72,33,213,24,75,120,241,157,240,245,153,176,170,200,33,191,239,71,193,88,233,199,206,248,
169,208,58,5,103,255,11,113,182,94,87,127,215,224,120,171,69,76,4,53,137,13,190,23,
54,155,255,118,18,3,111,225,199,181,179,171,190,134,112,3,100,159,157,222,157,145,124,105,
159,92,202,254,69,167,142,0,231,123,227,5,108,210,94,126,192,131,104,96,78,223,124,37,
150,135,129,33,241,65,123,227,146,1,220,128,229,162,16,38,65,253,192,254,164,40,123,74,
228,120,235,68,150,93,191,182,60,227,6,27,247,246,168,116,76,216,163,145,196,78,86,234,
123,207,57,235,253,124,160,231,67,146,47,69,49,114,94,68,140,107,180,158,150,205,158,226,
75,145,177,213,164,252,158,193,17,100,116,193,238,18,242,9,233,32,38,242,35,170,95,246,
154,165,53,65,187,167,173,158,23,245,109,83,108,63,166,240,52,43,72,195,84,49,133,152,
71,60,45,158,111,242,73,77,209,195,241,110,179,121,119,32,193,236,145,39,226,75,230,71,
118,222,223,4,18,148,4,59,19,199,208,24,132,30,49,7,126,128,230,106,68,101,251,30,
29,20,160,14,117,197,90,24,131,66,251,189,174,227,38,77,132,33,8,139,35,50,202,222,
254,1,134,181,169,71,13,191,211,24,8,231,172,245,74,90,32,28,33,211,1,217,244,158,
190,34,249,223,22,161,221,209,138,37,201,206,193,159,40,34,252,201,166,58,214,93,201,189,
188,87,131,127,193,250,41,106,186,222,26,227,118,71,127,221,4,195,226,70,250,142,110,86,
215,136,106,217,40,198,114,74,36,56,32,158,77,47,12,63,210,156,206,213,3,216,233,186,
183,173,45,30,76,224,24,53,42,27,27,8,251,240,181,202,123,92,249,101,38,6,159,43,
13,84,189,147,187,68,98,125,36,66,168,9,198,245,36,157,194,139,15,127,216,109,108,147,
41,50,180,0,212,36,192,65,100,16,94,189,205,89,130,73,231,1,31,108,155,172,206,90,
248,211,89,87,92,235,72,186,215,203,120,142,165,15,120,191,185,252,241,57,116,72,201,163,
73,179,228,197,114,161,131,69,244,52,74,83,9,218,254,152,193,19,112,152,11,78,122,251,
85,255,10,173,85,209,48,222,123,180,70,57,227,212,239,202,251,163,170,191,98,6,34,84,
160,241,3,253,203,238,151,122,99,197,30,196,239,235,226,69,30,24,121,138,125,20,34,124,
83,177,31,235,182,160,100,94,39,212,77,7,205,197,56,243,136,189,137,128,196,220,95,143,
156,180,203,141,220,40,88,82,164,170,225,95,188,34,123,5,140,145,36,129,36,169,26,129,
52,17,83,33,168,128,230,247,104,39,169,230,161,66,82,113,100,226,42,200,186,101,171,185,
170,89,238,142,128,0,126,89,76,6,70,192,119,128,201,175,190,29,214,170,53,210,23,195,
30,210,246,12,148,188,106,10,125,2,97,198,34,136,106,178,207,184,234,152,214,61,147,253,
190,57,162,63,194,103,90,193,82,108,255,1,185,21,103,226,26,22,33,219,84,204,174,108,
232,186,144,231,96,251,27,130,45,170,201,118,241,112,18,168,42,18,93,23,218,137,204,48,
90,133,139,66,90,210,214,198,20,216,45,126,120,135,204,175,119,226,234,224,180,151,206,63,
153,55,114,88,37,55,117,204,3,185,183,29,90,190,206,93,205,12,169,194,211,32,118,246,
247,241,110,28,129,119,229,230,58,136,88,19,187,75,160,139,76,90,21,231,78,250,100,226,
201,43,92,188,10,136,121,206,220,7,71,101,230,59,229,196,51,241,120,118,152,235,164,107,
195,81,23,26,155,170,177,70,75,67,239,61,89,16,215,186,108,140,94,78,213,42,73,136,
58,204,252,112,8,247,169,149,229,123,187,234,99,35,23,236,28,157,17,177,179,228,104,145,
201,207,57,29,182,39,72,185,238,159,78,26,208,59,235,86,29,218,131,45,2,208,26,4,
158,10,109,11,129,43,115,210,201,68,176,146,239,122,210,58,115,62,97,43,38,233,214,33,
63,53,131,180,222,240,217,137,89,210,129,59,170,146,78,105,121,131,244,222,166,54,151,61,
91,82,237,207,204,154,96,197,204,194,34,12,234,193,98,246,4,109,142,193,142,181,152,100,
160,182,216,110,73,17,141,182,243,122,4,180,195,118,86,54,193,16,130,103,53,197,231,86,
99,25,85,74,249,247,50,204,18,73,169,237,174,214,33,79,54,23,166,57,228,176,81,86,
194,152,26,225,32,150,137,21,203,220,197,101,33,19,42,248,236,206,73,17,152,214,149,156,
63,202,212,54,210,102,117,83,226,203,137,132,218,39,208,186,127,90,205,238,138,72,85,16,
255,79,123,100,87,144,150,241,45,147,80,33,131,179,207,72,69,78,205,64,3,80,127,186,
197,243,186,114,15,178,167,147,5,221,192,197,230,153,199,173,0,117,109,137,184,61,163,35,
148,150,182,233,198,16,249,124,253,186,192,30,106,120,29,151,156,49,217,54,72,98,15,218,
153,72,112,102,89,82,187,22,142,146,201,228,13,73,95,95,63,2,217,7,211,181,237,12,
215,8,190,33,113,215,19,69,115,60,79,63,173,1,58,61,60,144,111,89,130,41,70,169,
199,19,164,61,75,166,90,191,235,50,233,187,68,11,143,109,101,225,27,191,192,33,80,111,
127,254,227,197,129,247,146,197,97,158,146,30,56,186,29,200,225,172,90,239,93,221,236,12,
131,150,129,124,63,105,61,115,255,16,100,48,134,79,251,219,121,59,109,32,18,38,27,64,
114,179,232,154,217,243,4,170,74,239,219,26,146,170,244,149,101,41,154,194,102,255,181,63,
16,7,134,252,3,183,8,181,164,59,95,141,192,189,203,234,165,46,140,134,116,254,107,223,
245,226,189,131,175,200,134,241,180,8,133,150,73,121,96,173,188,23,226,75,41,56,40,23,
62,77,194,130,5,72,177,111,234,2,142,27,75,168,39,45,222,179,13,140,48,54,245,215,
193,231,145,177,225,109,141,242,32,80,141,20,101,124,225,14,35,36,157,84,179,183,183,197,
47,134,42,153,254,76,60,1,89,196,214,232,233,160,17,92,205,68,77,187,100,7,231,160,
28,135,10,124,8,122,153,179,99,116,44,230,51,112,193,2,75,68,53,60,235,32,165,162,
200,134,104,15,118,211,38,75,176,123,114,45,185,168,26,33,212,209,193,134,28,153,82,44,
74,80,123,138,234,55,165,55,73,98,56,142,125,125,236,239,10,194,76,147,125,125,146,60,
202,61,34,57,198,138,169,176,31,75,240,5,86,142,98,148,65,49,58,82,54,186,124,170,
106,225,132,142,49,111,107,111,207,54,44,27,25,114,110,12,92,156,115,117,174,158,181,228,
149,39,20,20,206,169,54,226,103,162,139,155,80,82,151,152,66,215,13,182,44,61,17,123,
123,148,210,193,56,75,210,73,165,245,16,18,69,184,76,71,193,171,47,49,132,180,38,72,
250,92,147,155,135,232,43,44,170,210,166,129,85,17,26,6,55,147,213,137,66,46,133,102,
199,239,147,3,242,139,233,85,125,37,46,80,74,201,103,35,194,127,47,186,72,163,9,223,
135,53,51,173,194,162,28,218,111,101,128,147,26,25,173,247,67,93,115,195,45,175,2,108,
172,160,49,21,21,18,124,252,254,19,87,163,218,60,138,156,133,138,131,37,190,27,30,71,
146,36,178,176,57,104,232,22,165,158,189,151,165,100,124,76,143,50,207,2,91,117,90,111,
109,205,18,115,195,218,67,126,215,244,20,241,92,210,83,40,244,155,32,191,15,97,64,15,
20,20,225,172,65,108,141,114,77,55,111,132,150,243,238,42,88,32,223,202,41,137,105,0,
91,165,158,36,47,94,87,216,27,122,36,187,114,160,61,77,83,228,69,187,147,73,67,144,
234,29,48,200,179,253,128,126,143,224,145,131,205,175,184,105,250,191,113,43,168,188,106,213,
96,48,16,189,147,140,158,134,4,127,126,136,198,71,205,187,28,57,122,253,7,37,172,227,
255,62,224,250,52,85,67,233,209,20,145,24,2,106,220,162,37,198,122,119,48,26,149,27,
223,151,52,106,175,238,95,111,212,37,196,193,158,92,71,10,173,158,236,237,119,186,228,100,
172,154,0,70,199,243,133,182,109,122,185,38,244,138,126,189,132,104,189,111,187,162,146,222,
68,112,215,250,244,86,114,203,108,203,170,193,32,218,105,122,72,147,244,70,120,38,19,64,
123,72,12,168,35,54,54,220,87,82,86,108,113,70,215,224,58,29,231,43,236,51,247,138,
132,150,93,9,61,34,189,23,65,116,122,51,75,202,206,76,199,66,202,143,49,234,231,0,
16,128,37,154,244,122,33,115,71,53,35,199,140,205,93,59,205,127,68,166,128,66,248,143,
136,212,171,141,163,251,42,103,44,191,125,48,69,128,114,156,123,34,134,42,140,156,19,198,
207,169,230,27,154,3,44,2,178,44,9,124,156,1,126,28,80,85,31,225,86,116,110,63,
223,13,137,89,243,24,44,124,218,1,3,144,63,234,200,195,47,172,101,59,98,53,121,191,
77,122,103,202,3,124,79,143,203,204,61,7,181,245,128,174,102,239,83,249,102,181,218,202,
138,152,245,40,102,91,92,14,245,98,107,109,118,114,123,115,150,143,92,49,106,224,42,165,
6,52,239,83,194,229,122,74,59,0,34,66,129,254,83,73,250,2,126,66,17,125,227,155,
2,163,46,110,215,177,162,148,227,133,127,151,217,220,58,16,225,109,67,91,137,200,252,202,
193,253,201,225,194,83,113,58,237,242,50,61,70,205,108,40,127,16,66,229,185,45,176,241,
212,31,38,18,192,5,172,102,84,98,56,179,247,107,33,253,169,118,102,190,77,17,157,219,
91,178,11,187,47,253,99,67,108,156,181,175,74,116,7,112,198,145,92,39,125,121,251,196,
129,34,130,72,227,78,28,194,32,181,40,3,212,22,79,88,120,142,68,43,1,171,62,136,
199,83,164,59,0,147,1,16,104,247,18,13,170,70,65,138,110,232,166,100,122,33,230,194,
209,77,76,181,14,68,39,84,141,166,219,77,41,235,93,173,62,249,246,103,4,168,16,82,
160,243,247,146,139,26,70,41,136,223,221,34,14,191,69,170,219,100,79,239,104,124,240,2,
44,167,186,247,101,33,64,186,15,153,124,180,74,115,191,129,12,24,70,54,178,112,250,126,
104,21,228,41,189,90,85,53,226,228,161,225,136,79,123,236,26,112,110,129,160,189,15,142,
80,67,17,129,65,217,65,70,57,137,76,45,35,215,82,244,198,192,75,45,20,112,188,17,
199,77,18,41,243,239,154,165,155,61,243,197,39,250,161,110,4,158,22,87,155,89,129,150,
229,201,73,71,238,117,184,19,200,102,163,161,113,146,44,83,138,116,44,124,78,113,30,12,
127,74,244,237,58,36,245,108,66,195,240,135,53,93,134,203,110,14,192,68,85,57,14,73,
31,114,142,152,139,146,131,252,139,156,216,153,87,45,206,93,180,159,140,189,64,250,220,92,
170,28,215,33,94,114,139,250,217,239,138,189,188,59,109,70,111,190,243,248,74,37,142,111,
250,210,230,233,156,50,107,9,195,99,75,222,42,236,149,25,138,22,28,197,210,169,163,199,
110,207,243,248,133,51,230,47,18,133,114,93,180,151,129,133,242,203,194,163,79,42,26,36,
220,154,44,232,57,56,196,50,149,45,227,234,60,111,166,22,22,167,222,152,136,77,204,92,
126,149,158,140,46,24,0,201,143,59,8,251,223,118,29,241,21,80,82,123,250,195,51,252,
179,158,249,213,103,96,49,70,226,240,130,68,81,88,29,193,170,109,160,20,78,172,215,179,
74,41,242,42,40,179,21,228,132,245,235,117,203,30,188,76,243,64,114,94,247,144,91,87,
143,19,177,136,166,24,45,126,80,10,91,3,169,156,115,128,254,184,141,214,249,109,205,13,
101,141,131,6,44,52,235,18,33,66,149,232,39,33,22,47,203,161,133,8,83,81,187,138,
23,250,210,156,176,126,53,232,229,218,90,178,0,184,192,5,16,56,1,37,220,243,224,190,
212,193,172,117,86,15,210,8,48,34,111,194,226,93,126,144,134,106,56,231,111,63,18,125,
11,19,147,140,153,37,72,3,76,124,31,26,142,198,151,79,207,254,169,163,76,103,39,194,
113,33,100,179,53,191,37,195,50,61,16,168,64,215,20,198,15,35,135,123,130,57,117,123,
7,157,213,42,20,211,54,242,212,159,166,223,91,190,20,254,194,75,64,95,39,114,178,114,
208,223,12,101,220,136,126,244,5,102,252,79,216,35,187,107,2,60,177,123,104,208,142,242,
138,165,47,167,99,254,145,10,138,205,155,129,216,126,64,212,111,241,29,118,223,64,178,141,
115,115,2,255,6,223,98,0,19,28,183,250,127,239,25,174,219,78,179,0,134,9,125,34,
113,27,146,152,19,137,225,188,156,15,14,209,242,110,168,37,73,220,195,62,38,193,21,185,
16,90,6,236,229,11,155,160,182,213,51,190,225,74,150,148,180,140,165,3,35,49,150,101,
214,39,151,76,206,253,140,199,155,7,235,127,14,199,16,186,109,17,156,31,150,28,160,205,
239,48,188,37,32,127,132,252,156,239,235,236,231,29,197,107,181,104,192,187,152,210,14,220,
19,69,133,52,220,163,206,158,221,0,122,102,183,41,27,142,36,219,9,214,77,218,12,199,
22,94,233,121,225,14,61,20,0,215,2,91,126,48,167,93,131,3,106,93,119,73,86,245,
144,141,69,219,156,176,192,106,226,121,153,158,157,78,228,137,6,203,5,67,139,251,134,128,
76,110,241,99,203,119,125,93,57,207,67,153,247,225,125,126,18,68,158,208,246,32,147,109,
128,149,17,224,119,195,81,95,165,243,49,1,188,73,20,189,30,137,51,163,78,117,199,255,
67,167,89,40,127,84,14,232,136,15,152,206,6,243,25,239,102,251,158,106,119,96,41,100,
74,146,122,136,155,0,100,221,108,134,13,235,40,50,111,28,12,120,73,49,156,237,234,54,
253,199,211,92,227,69,60,164,91,240,216,216,91,245,239,83,63,44,154,136,120,225,112,151,
104,233,126,171,51,95,121,83,170,184,152,143,42,183,119,172,232,244,6,219,137,90,153,93,
25,138,117,20,172,215,134,200,11,50,174,225,230,249,71,189,163,248,1,106,91,206,127,140,
99,35,128,130,37,115,128,11,160,50,133,193,145,40,125,38,11,72,224,165,92,228,24,235,
133,215,161,121,63,76,175,90,215,162,253,192,86,226,227,253,206,110,96,172,30,36,104,237,
213,13,34,215,177,248,184,130,165,110,34,224,159,251,71,90,123,250,135,207,53,50,240,157,
154,212,206,238,129,100,109,80,59,191,37,234,159,89,13,208,82,196,255,67,30,31,181,99,
105,80,163,236,252,130,60,26,215,244,48,13,78,63,131,165,91,178,225,91,72,30,167,112,
1,232,41,70,149,216,59,162,106,169,129,16,192,209,251,135,146,153,54,35,88,45,253,87,
226,198,245,125,210,37,33,136,222,248,176,71,31,163,160,133,204,249,17,98,168,121,224,72,
39,247,27,97,195,63,231,217,245,229,73,120,64,204,253,5,72,150,204,127,114,203,112,4,
244,230,103,187,16,173,188,25,178,200,33,41,143,247,59,126,226,58,216,68,100,241,53,32,
211,177,175,107,132,33,122,81,4,178,131,82,212,160,62,156,12,11,13,28,134,254,179,121,
176,225,166,27,21,224,245,23,181,196,172,171,146,35,11,60,35,180,147,69,114,135,135,129,
123,111,35,213,95,148,243,170,160,255,57,21,250,160,4,59,191,11,255,189,226,75,124,123,
224,195,50,208,24,208,30,193,0,4,85,156,17,122,141,132,11,59,32,200,205,61,41,175,
171,180,70,237,156,225,233,61,32,79,11,164,214,54,202,61,163,226,245,121,148,87,194,22,
104,69,12,136,68,224,62,147,206,227,246,90,215,13,197,185,14,74,160,255,218,233,50,211,
180,83,173,113,47,170,101,153,149,193,195,8,138,45,63,151,221,38,148,174,246,95,251,253,
228,201,173,6,79,252,146,237,87,152,0,16,222,66,98,246,205,114,179,81,25,205,217,141,
242,220,228,54,164,34,89,49,43,94,43,0,209,163,224,192,186,46,44,15,48,251,244,121,
98,148,193,207,44,230,235,156,221,79,173,175,57,148,171,14,6,77,101,126,171,51,48,49,
116,171,238,15,225,99,69,195,123,86,254,174,67,192,237,226,95,171,243,15,14,85,0,62,
24,42,40,23,219,226,110,76,73,77,229,129,190,2,80,147,28,14,209,35,158,232,174,125,
71,60,96,135,174,5,51,2,116,233,222,161,115,222,136,231,155,191,15,136,64,201,187,217,
32,222,253,34,125,2,37,56,214,46,86,197,163,120,94,85,174,41,164,23,23,54,178,222,
182,113,128,230,96,136,119,213,138,148,83,173,65,218,79,178,109,72,69,22,117,105,206,210,
124,161,178,245,97,47,77,116,21,184,147,83,86,122,148,13,90,172,25,112,92,36,52,249,
144,68,160,82,113,34,137,246,144,223,153,160,184,235,107,169,121,236,108,236,157,159,105,151,
30,171,206,81,76,75,7,22,28,242,74,1,115,94,83,5,189,161,100,86,81,160,130,92,
35,52,188,155,67,36,136,107,113,56,97,30,195,200,213,193,62,107,116,146,8,222,13,149,
163,127,201,192,29,4,129,46,49,238,29,46,85,199,171,43,193,20,244,199,126,109,199,173,
71,232,212,231,209,213,24,40,74,57,30,217,100,75,34,209,139,180,211,104,219,186,136,249,
124,141,189,216,95,227,137,100,154,244,7,159,145,69,215,159,210,224,177,133,233,122,77,231,
10,38,105,54,235,11,249,65,160,225,94,222,17,213,51,165,8,237,240,189,91,21,38,66,
118,136,183,32,185,186,211,162,190,229,16,249,243,3,61,120,127,106,215,165,0,108,206,225,
151,13,189,50,172,154,150,51,226,225,110,235,176,238,116,251,59,119,242,172,156,19,248,137,
54,156,170,100,106,38,41,80,112,119,132,56,172,79,33,18,88,157,133,18,138,18,46,29,
96,98,21,11,83,93,42,111,57,230,233,11,186,222,242,111,165,0,212,142,14,49,72,19,
31,191,116,157,156,142,147,243,200,86,211,55,171,171,225,144,207,126,196,95,122,243,81,171,
37,216,26,241,209,98,204,116,195,47,133,161,195,183,152,179,118,254,228,4,183,188,90,182,
65,251,45,89,127,134,192,45,195,90,5,249,3,80,169,150,132,114,177,240,27,194,54,151,
229,182,3,55,120,111,142,44,60,39,239,133,94,26,74,9,49,94,126,121,246,230,178,75,
66,234,211,184,202,67,247,242,249,182,52,150,49,207,174,238,44,72,129,123,16,37,64,64,
70,180,109,2,35,86,47,215,85,35,8,85,218,227,160,119,243,254,74,141,208,109,199,120,
244,3,229,148,84,197,252,54,145,245,140,68,197,64,167,217,182,11,11,169,124,202,235,151,
148,229,79,22,53,250,97,162,27,190,0,175,83,124,14,214,140,44,113,150,227,154,234,64,
223,235,170,151,224,150,36,125,234,233,181,0,179,38,79,186,204,20,249,91,229,175,84,136,
107,71,221,162,124,16,233,87,197,85,192,242,200,213,50,124,35,18,142,40,64,106,200,243,
174,9,192,14,70,52,111,193,163,1,184,220,56,143,79,117,72,189,33,175,113,222,101,23,
19,168,104,52,106,107,130,65,103,235,92,208,42,39,110,11,176,42,149,229,185,199,171,177,
196,182,239,120,113,54,206,178,113,103,99,183,201,133,209,213,53,60,52,114,237,184,39,125,
149,107,251,148,58,131,237,137,108,226,129,6,38,249,224,194,235,204,184,66,134,9,32,251,
13,31,53,78,33,205,209,141,215,218,70,32,226,105,71,72,84,174,145,242,130,75,118,174,
235,55,169,195,226,30,9,176,29,116,161,182,145,32,44,58,26,174,189,38,189,80,209,115,
140,9,50,95,234,207,137,37,200,138,195,69,233,191,193,168,114,150,255,19,221,146,23,25,
12,197,135,204,13,8,189,133,234,87,161,37,98,211,18,189,92,156,39,2,89,164,77,167,
245,18,224,122,176,117,42,159,176,241,126,170,151,70,31,193,69,205,254,68,71,17,2,177,
212,106,147,175,208,176,240,18,22,165,41,205,107,10,202,183,217,249,174,46,139,251,32,170,
241,83,4,17,206,179,80,86,19,207,19,25,154,80,168,172,91,184,14,47,50,208,19,247,
106,30,14,250,70,209,210,161,44,153,108,249,242,121,56,17,31,255,91,30,228,9,137,118,
98,97,29,94,34,173,195,52,160,140,84,66,170,146,105,231,156,82,194,112,15,79,86,147,
155,206,251,115,17,27,130,233,33,96,154,53,7,251,167,164,69,42,204,17,118,175,221,104,
184,24,8,159,16,186,59,144,132,218,75,158,46,220,235,139,142,70,139,63,129,215,133,219,
236,221,157,232,96,54,220,40,137,58,232,135,201,98,154,211,89,176,74,84,75,176,74,8,
17,93,185,205,65,10,125,102,96,61,9,229,58,251,239,225,221,125,98,102,84,180,121,7,
125,161,53,61,245,169,5,2,111,21,9,147,46,90,189,84,96,174,159,102,22,180,64,43,
99,222,82,1,73,158,22,200,44,223,20,10,97,45,184,207,150,127,238,150,207,100,61,110,
134,71,100,205,247,64,78,204,64,159,53,184,189,106,1,87,94,192,19,52,57,187,217,80,
188,189,246,159,60,253,145,97,177,97,139,221,177,95,230,90,199,27,79,186,27,128,230,210,
236,146,219,26,235,74,255,3,110,243,8,57,171,7,90,3,110,173,111,176,214,99,62,148,
238,213,4,107,140,248,202,193,143,244,55,90,132,34,89,8,191,160,143,227,99,251,91,173,
111,116,23,120,206,18,206,197,195,171,226,223,73,206,64,159,180,128,124,193,118,188,28,212,
140,196,73,221,156,25,225,220,137,74,177,69,162,175,14,238,61,155,14,88,111,89,238,25,
98,133,40,69,116,229,76,61,0,0,100,52,252,111,14,157,148,184,176,200,203,164,87,197,
71,187,36,217,208,229,192,154,185,214,228,218,34,149,125,170,33,156,7,146,21,57,164,134,
34,232,42,77,102,193,204,121,214,109,169,189,166,148,236,179,31,12,114,137,207,206,116,122,
153,148,255,22,167,117,191,211,19,58,52,195,212,197,195,214,33,144,75,236,197,232,246,142,
204,172,67,148,192,68,206,125,204,42,100,184,40,179,88,30,25,16,96,234,17,170,230,159,
105,179,162,116,3,66,43,199,130,152,32,188,211,109,74,237,198,12,140,61,228,162,103,72,
120,11,3,243,199,56,223,180,28,78,45,42,224,33,32,53,63,67,88,222,198,114,184,87,
47,170,95,177,223,151,253,124,233,230,186,46,248,58,245,10,219,12,0,149,122,49,232,141,
144,171,225,36,127,249,202,91,253,121,82,31,171,175,55,139,163,115,49,56,43,225,154,81,
27,3,47,124,53,120,174,93,44,45,44,210,191,208,127,114,224,253,187,18,230,254,220,125,
201,146,61,154,62,101,98,60,89,0,184,20,149,213,67,3,138,254,228,135,71,19,106,58,
189,21,22,138,20,126,173,165,85,117,104,182,154,179,215,213,160,243,21,243,184,220,187,145,
176,216,240,2,201,251,12,34,88,74,32,52,181,102,62,216,161,0,60,114,197,243,147,185,
7,230,235,5,182,251,150,250,61,46,172,47,36,2,195,43,54,10,159,107,202,148,242,103,
211,34,80,187,65,116,82,247,113,245,102,141,229,142,101,107,158,142,26,66,130,113,60,20,
191,31,37,220,113,162,59,88,169,166,121,137,43,162,161,170,90,150,115,111,164,33,225,61,
160,193,212,113,248,26,207,109,146,28,207,203,20,37,42,126,217,234,139,86,99,187,173,45,
249,56,243,102,201,131,175,158,122,208,84,125,124,84,115,26,22,208,18,227,169,176,221,231,
154,89,23,182,212,219,15,247,146,102,32,158,179,135,172,183,58,214,214,217,108,24,170,179,
32,204,98,239,112,19,78,99,212,11,17,68,137,208,78,144,28,60,129,211,106,83,16,149,
50,139,51,200,45,147,91,121,156,106,143,196,63,67,176,154,23,84,77,249,85,208,65,119,
73,11,47,12,20,45,205,242,11,0,104,173,90,129,152,119,222,38,98,30,136,121,14,68,
126,17,80,245,154,170,218,15,143,240,84,252,158,0,181,252,66,143,103,24,38,97,85,140,
145,238,198,137,200,154,190,173,15,225,197,149,64,194,110,47,209,20,107,134,102,21,70,244,
172,32,155,200,243,50,108,101,113,7,105,19,147,112,49,129,13,44,98,17,207,121,127,218,
242,32,223,236,76,95,242,249,47,240,37,5,212,138,250,219,252,214,114,100,45,193,147,187,
68,203,148,85,171,243,102,208,150,251,48,71,3,63,12,213,36,226,246,23,91,26,244,43,
90,208,6,58,233,45,124,252,166,162,130,28,105,141,216,125,220,236,236,67,136,185,113,22,
119,67,254,34,2,55,69,186,20,30,239,60,99,204,164,113,69,142,104,115,1,143,6,253,
195,99,64,230,206,249,228,83,48,180,36,228,148,239,154,168,109,145,180,48,219,104,33,187,
253,234,96,228,174,39,199,54,101,218,226,213,166,184,126,126,148,108,240,39,160,34,41,150,
145,35,202,119,162,113,48,70,198,100,115,141,161,127,104,232,104,137,2,143,236,248,139,29,
110,198,30,207,104,242,4,179,169,194,182,218,48,109,20,178,15,121,41,134,250,3,12,232,
120,232,72,65,207,18,70,28,8,217,141,88,8,63,209,225,253,148,215,1,28,92,116,158,
57,20,223,60,178,97,11,139,85,191,86,237,139,38,240,73,228,182,129,113,146,115,172,208,
239,145,235,58,137,109,253,109,240,93,60,62,23,250,186,182,211,48,80,235,103,26,119,224,
35,154,222,14,11,112,117,15,206,100,203,113,32,251,49,140,164,255,51,224,82,89,27,222,
150,179,48,187,125,73,151,126,61,86,11,179,230,94,252,246,247,89,26,34,46,80,233,229,
13,233,127,92,251,133,64,3,17,106,157,70,128,167,190,96,31,45,147,157,183,157,91,136,
91,196,50,27,82,77,39,234,182,142,196,67,245,161,58,147,24,170,0,252,186,189,196,197,
8,226,184,208,104,208,235,98,
};

/* robot50: 1840 bytes */
static const uint8_t lva_robot50[1840] = {
76,86,65,49,2,32,50,0,50,0,26,0,83,0,32,0,8,0,0,1,48,7,0,0,
0,0,0,0,210,208,15,113,0,0,0,0,140,132,228,24,138,89,230,79,81,33,55,255,
119,72,239,132,111,57,69,255,212,171,209,112,79,188,231,125,101,52,238,200,91,39,242,254,
184,110,39,255,126,49,244,249,65,177,234,187,203,177,210,163,155,113,137,255,160,68,254,252,
166,141,216,210,239,149,210,197,51,168,233,244,247,174,57,255,247,139,217,228,205,196,213,210,
58,188,251,255,203,155,181,255,190,140,238,254,178,165,205,255,222,169,203,255,253,158,220,255,
76,230,255,255,223,201,215,255,251,192,226,255,250,222,236,255,212,28,216,248,132,31,68,225,
183,68,93,68,97,136,81,26,66,191,111,157,159,210,35,70,63,46,254,153,215,208,74,234,
136,105,55,229,226,79,201,64,215,57,228,228,37,6,227,141,158,83,242,155,237,16,82,129,
172,164,219,38,29,94,240,137,192,49,36,253,47,202,200,43,212,112,123,149,239,61,159,110,
9,36,110,159,115,235,202,225,234,77,32,240,92,39,130,133,199,133,96,85,145,170,37,123,
86,42,29,130,127,15,58,111,90,117,214,94,69,139,148,250,87,11,163,178,106,225,222,217,
117,12,22,160,67,224,71,226,92,141,218,117,136,148,17,187,154,187,233,189,10,174,252,124,
66,105,48,206,91,70,70,7,189,206,43,123,73,212,141,32,58,80,150,121,40,57,242,51,
132,203,158,30,254,109,148,76,246,162,65,121,9,141,183,26,67,251,252,217,135,149,177,96,
170,156,25,22,208,175,47,216,162,238,132,131,111,141,229,189,16,15,200,168,14,136,66,27,
170,57,114,135,114,215,28,248,253,18,77,163,97,138,28,253,67,104,1,159,145,119,102,231,
252,117,95,23,201,212,133,48,153,50,213,228,167,38,156,150,159,207,220,10,38,22,60,114,
153,36,53,130,164,43,128,147,221,156,111,244,152,58,38,197,112,123,202,81,136,49,202,101,
171,160,189,9,154,160,232,122,3,220,135,223,5,162,129,109,253,160,91,107,40,20,17,242,
186,54,154,53,143,54,116,75,226,223,167,135,96,42,29,115,83,64,151,91,110,21,182,151,
29,131,122,186,212,4,182,193,239,94,56,149,79,108,209,228,157,242,236,77,153,108,132,37,
25,79,3,92,181,214,227,64,91,181,85,4,10,172,245,170,192,118,200,201,13,127,201,240,
4,47,124,60,35,97,175,230,103,133,61,136,116,59,115,1,152,7,250,254,241,3,104,165,
254,135,80,149,155,180,122,159,132,89,58,0,102,221,224,125,183,243,71,233,170,172,233,59,
121,113,121,134,96,28,226,117,253,6,149,255,249,70,54,172,66,20,231,29,98,157,172,231,
12,0,239,88,116,144,30,89,195,211,17,36,193,253,180,247,156,36,9,78,134,149,249,228,
88,68,217,212,200,62,202,21,195,14,216,209,224,109,84,38,178,135,10,101,9,158,161,39,
151,21,150,123,0,214,94,240,102,154,153,140,128,124,234,183,246,134,12,20,16,35,35,132,
222,138,194,250,147,17,235,139,139,136,2,6,193,2,79,100,96,211,4,70,115,60,248,201,
183,141,78,250,212,57,181,198,28,13,179,12,138,61,166,136,251,106,172,138,145,96,224,111,
236,88,7,176,124,157,210,113,190,133,108,220,189,216,76,75,161,86,87,198,13,116,187,104,
153,171,97,133,13,140,140,135,31,149,129,62,88,244,36,175,88,135,189,101,60,0,166,114,
126,247,123,100,15,249,87,185,141,118,54,179,51,181,229,65,92,195,233,86,9,140,113,46,
32,17,169,249,156,58,65,144,162,226,65,21,253,224,192,4,105,242,181,219,198,218,188,226,
176,234,92,243,38,39,26,255,22,211,173,176,196,60,163,15,130,97,13,105,207,12,99,20,
154,21,187,44,157,58,116,144,58,42,13,154,102,144,255,182,159,153,8,133,178,240,87,158,
114,53,245,144,94,144,132,45,130,166,243,74,21,42,188,176,29,63,97,138,192,229,77,11,
124,174,164,169,3,130,173,95,198,33,182,244,197,48,88,62,252,245,6,72,120,196,236,74,
207,143,22,154,187,254,182,165,223,90,36,91,72,52,162,15,180,57,37,243,29,243,215,6,
205,106,175,14,134,111,112,91,229,194,241,232,217,249,145,249,124,42,149,207,56,56,142,172,
202,24,19,22,157,170,100,185,36,102,152,112,161,235,74,137,11,206,243,196,132,70,25,101,
196,56,37,247,134,40,61,189,153,151,244,143,155,239,231,230,95,203,117,23,36,72,26,175,
171,131,155,163,55,57,41,251,18,198,191,4,113,88,121,195,178,9,99,6,180,18,86,101,
190,162,134,137,27,84,118,21,136,249,36,12,155,75,138,239,62,157,236,131,241,116,83,215,
28,136,73,81,116,148,254,36,16,230,51,10,67,122,67,1,12,22,45,203,19,210,219,11,
206,38,186,158,107,199,26,124,178,186,7,99,51,158,65,190,113,8,113,45,158,148,70,228,
121,62,8,83,69,6,237,177,45,247,202,25,16,101,26,44,55,220,99,158,191,107,81,161,
237,136,59,221,53,77,218,211,63,11,180,95,228,67,7,187,4,120,183,11,52,128,218,150,
160,159,72,100,44,161,235,123,4,67,104,47,113,107,51,40,212,230,110,218,168,245,254,89,
59,87,197,26,89,193,30,67,119,98,235,84,25,250,24,156,144,186,20,166,215,96,123,204,
8,230,80,236,190,84,16,4,61,240,250,115,212,220,119,53,31,220,94,167,78,86,178,229,
91,82,173,113,217,61,105,244,161,116,163,59,96,115,9,153,17,100,227,128,207,109,135,178,
46,11,71,167,49,189,137,166,16,48,243,213,129,125,112,198,77,14,91,122,128,153,252,110,
14,156,204,79,62,145,123,223,92,94,55,25,98,143,63,79,22,134,46,79,162,111,161,16,
144,93,116,93,70,80,67,116,103,20,215,35,48,217,74,93,210,166,52,225,255,173,206,245,
195,213,164,209,250,151,187,183,167,255,211,201,117,65,30,161,160,35,77,11,48,33,4,228,
126,53,182,21,147,69,198,226,3,213,150,152,67,92,202,26,88,149,249,154,97,17,14,35,
214,23,246,77,64,65,143,187,58,118,134,148,148,178,39,169,28,208,101,194,86,148,209,70,
96,45,250,177,8,178,116,138,180,102,161,30,92,73,142,145,167,77,197,73,47,226,151,154,
15,52,152,84,153,153,68,252,154,107,15,178,126,150,155,22,45,214,128,35,128,134,154,188,
231,254,106,251,201,5,182,92,205,152,189,130,47,140,137,148,145,247,65,180,203,44,233,122,
116,80,222,10,47,103,9,103,40,161,185,117,80,251,240,5,122,163,83,81,158,48,142,196,
118,196,112,123,233,138,231,55,16,28,252,92,95,221,198,36,93,190,36,89,214,175,96,73,
193,251,64,190,62,131,146,143,246,227,239,133,163,130,133,18,75,210,243,239,115,84,194,255,
112,49,104,217,255,37,203,211,243,94,121,52,153,189,211,34,47,179,167,94,171,21,79,86,
172,6,10,43,18,115,253,47,50,26,19,189,184,97,245,106,209,76,30,251,125,121,161,69,
35,28,20,11,165,59,247,71,90,175,53,107,66,95,52,253,32,147,81,2,39,33,37,88,
147,112,189,175,205,119,79,139,215,87,2,50,255,138,33,26,30,253,180,24,121,93,166,229,
214,250,4,206,158,134,50,203,67,229,126,18,119,166,116,42,231,72,180,139,71,21,34,188,
104,140,163,36,53,242,39,73,197,175,205,235,37,18,160,160,29,166,96,157,67,119,147,127,
94,237,135,88,127,82,70,67,6,223,93,21,185,206,92,42,200,85,44,70,108,136,221,60,
10,3,153,78,122,108,74,83,133,253,231,219,105,135,201,162,180,167,227,184,79,255,168,94,
203,53,137,25,187,1,190,51,10,46,131,243,67,18,123,242,235,77,50,58,147,169,179,128,
191,80,130,56,138,143,10,187,129,254,31,8,77,121,139,77,87,203,126,81,68,10,46,202,
145,177,92,249,224,173,81,59,133,3,249,14,118,212,198,111,6,36,82,30,30,235,179,1,
166,133,48,64,146,249,245,124,175,233,185,8,146,192,155,116,
};

/* party50: 6508 bytes */
static const uint8_t lva_party50[6508] = {
76,86,65,49,2,32,50,0,50,0,31,0,83,0,32,0,16,0,0,1,108,25,0,0,
0,0,0,0,83,36,199,128,0,0,0,0,169,126,167,22,166,116,161,52,125,121,219,80,
218,145,74,93,147,55,220,117,107,154,219,125,214,135,75,145,150,51,225,171,219,113,91,193,
143,38,223,234,94,160,219,171,230,169,56,183,180,116,61,252,218,114,38,254,155,105,243,203,
135,117,127,253,164,42,246,255,85,125,180,252,52,124,209,255,250,105,59,254,208,107,122,253,
84,113,236,255,240,181,54,219,161,110,191,253,95,185,245,208,248,148,53,254,119,117,250,255,
56,155,239,255,249,180,46,254,84,184,253,254,254,226,62,251,210,64,106,243,130,88,125,110,
133,44,121,80,177,167,39,2,253,204,124,187,138,199,90,62,137,101,68,103,123,40,63,237,
197,211,199,86,34,251,136,151,189,117,156,209,15,74,252,178,191,78,224,111,154,135,212,91,
128,178,232,124,46,145,159,168,44,98,111,229,26,147,248,2,134,157,141,96,48,93,58,161,
70,207,17,94,152,212,194,55,64,120,37,214,152,34,83,130,5,190,160,212,197,59,51,182,
27,120,166,214,22,90,16,186,241,52,101,246,23,79,81,143,150,93,25,139,27,89,218,133,
99,85,101,251,124,51,210,251,181,200,148,118,12,131,196,88,163,62,102,220,151,54,57,244,
214,111,243,132,191,183,252,177,87,167,105,99,251,79,7,158,62,110,22,231,41,28,9,98,
249,183,33,101,64,157,206,8,218,221,172,179,94,109,131,166,248,201,156,41,18,234,0,205,
238,224,241,101,201,153,217,196,161,17,58,165,207,154,89,233,176,143,176,229,80,180,103,163,
157,20,71,246,29,110,202,30,193,146,161,143,230,209,208,64,196,166,170,110,101,117,83,49,
144,140,133,219,166,155,29,56,204,120,27,18,43,161,171,161,200,115,138,103,216,192,146,226,
14,7,23,83,171,204,244,235,71,214,134,48,9,202,61,25,80,84,52,4,66,216,225,83,
128,113,207,80,126,213,134,41,191,38,209,190,247,168,142,132,130,37,127,93,111,190,252,4,
35,52,19,208,129,174,97,70,101,146,240,11,8,130,220,89,253,165,117,140,238,210,139,112,
244,118,148,54,158,208,41,9,225,89,191,32,248,189,168,206,129,236,26,146,43,201,141,155,
22,53,97,7,95,204,161,96,77,201,201,113,16,154,43,182,251,78,88,245,194,221,71,93,
234,165,190,125,23,94,189,78,150,151,252,66,237,149,240,223,59,193,26,61,225,158,143,141,
143,241,188,212,26,88,12,80,220,210,227,97,151,53,4,21,205,141,168,208,20,145,212,211,
219,249,26,245,104,30,79,40,131,220,212,140,221,112,145,6,198,184,164,45,178,203,73,127,
9,171,211,129,222,48,173,220,188,234,11,148,237,109,97,60,86,81,66,228,189,112,28,2,
101,120,241,40,214,220,136,167,71,145,112,125,16,231,249,188,110,228,141,88,101,105,242,14,
230,151,173,150,249,83,238,150,16,73,151,186,44,145,133,162,98,188,178,232,107,180,122,63,
179,172,130,167,189,249,124,81,101,249,176,41,3,224,169,126,99,98,170,178,133,117,96,113,
183,6,110,255,156,45,193,3,81,146,20,39,105,22,141,70,255,57,52,212,11,12,163,53,
129,46,31,32,0,0,0,38,166,42,63,245,58,143,31,207,145,94,124,183,5,4,136,33,
202,137,145,48,222,189,153,55,19,73,235,244,187,173,173,72,8,157,200,87,63,94,140,38,
221,140,211,197,124,87,177,127,76,246,55,206,176,234,233,32,211,245,142,101,68,55,63,159,
188,123,195,121,146,41,14,171,241,53,85,145,11,152,129,137,127,179,13,76,209,145,80,64,
174,113,249,219,72,83,41,40,32,215,21,37,121,169,143,126,80,42,237,61,128,193,93,111,
225,138,238,75,211,166,161,57,242,167,107,191,79,167,134,229,70,200,105,147,210,67,57,28,
213,41,34,47,249,115,29,247,153,220,61,221,14,182,249,207,152,214,204,215,126,67,12,181,
47,156,9,218,122,72,70,169,114,3,143,232,3,84,27,19,198,8,14,40,114,160,173,176,
38,116,122,52,234,165,245,87,133,15,73,108,165,72,189,124,10,151,120,120,199,102,252,13,
193,118,2,143,9,155,239,189,60,238,239,235,220,188,48,56,37,159,50,252,227,105,118,176,
31,157,209,252,26,15,192,152,185,173,42,5,200,9,251,13,169,176,152,70,169,205,168,114,
250,94,57,137,122,194,235,130,126,76,143,210,55,183,66,204,151,251,31,209,234,52,190,109,
242,124,123,194,246,17,9,0,92,234,108,152,48,98,85,168,65,133,103,78,76,74,255,163,
137,225,121,232,155,211,109,5,206,202,93,214,185,113,124,118,254,246,226,87,202,228,184,142,
8,246,252,252,180,226,144,122,30,152,71,228,188,127,72,253,138,168,237,41,8,88,58,30,
112,211,211,221,85,155,236,104,9,33,95,8,114,179,83,80,122,75,188,76,246,99,127,141,
118,170,105,19,79,235,76,22,11,117,135,6,85,82,107,217,37,14,167,69,239,138,236,109,
165,103,241,20,16,27,164,169,118,164,8,57,138,174,197,214,8,70,3,156,134,116,241,192,
19,130,105,209,151,184,117,193,59,172,240,69,68,13,5,79,193,166,192,35,139,138,228,136,
89,116,179,36,57,10,193,46,151,146,100,146,57,157,163,240,57,65,82,102,209,135,242,177,
40,50,94,178,182,161,163,82,234,139,93,213,119,62,183,0,247,135,159,225,69,211,180,213,
113,156,231,15,81,30,118,64,11,52,204,161,108,179,169,135,174,31,71,233,145,118,9,217,
42,100,15,92,68,213,148,172,249,106,159,167,24,127,105,31,101,218,38,139,72,159,154,69,
175,74,181,47,214,108,150,141,104,188,157,204,232,181,88,151,88,208,253,104,2,98,23,151,
150,227,113,115,49,50,129,43,207,125,33,235,150,106,232,116,76,227,99,143,240,73,33,212,
27,165,187,58,114,241,151,189,103,57,124,83,29,228,107,204,181,249,88,31,105,170,11,184,
132,243,100,232,26,217,225,140,221,6,1,219,194,197,36,191,80,64,233,3,75,121,52,96,
200,67,155,216,160,226,69,201,201,143,117,78,210,235,174,130,32,190,199,165,117,240,123,76,
201,167,7,160,31,88,166,23,93,94,221,184,187,200,95,245,176,150,113,98,87,154,134,69,
89,230,255,36,43,131,45,172,193,163,9,119,23,169,98,116,75,54,67,215,149,234,143,194,
198,104,16,61,218,199,89,122,98,70,239,85,148,41,155,42,220,161,51,218,203,210,62,215,
250,175,6,170,193,90,109,10,197,217,130,111,216,165,43,12,230,183,221,176,45,134,25,149,
145,150,188,39,255,84,52,152,153,68,10,251,228,248,98,73,40,22,184,11,52,91,114,204,
169,79,124,126,176,178,178,167,184,89,157,19,7,203,247,246,68,134,130,57,25,179,77,68,
243,1,232,170,28,73,129,63,199,61,251,254,74,103,195,207,192,21,47,85,194,123,174,137,
245,28,224,210,58,45,251,252,225,231,141,191,195,76,247,152,30,227,6,15,142,105,156,40,
93,248,178,237,110,19,148,116,71,193,3,124,44,104,210,147,248,199,230,84,106,182,82,74,
197,95,168,227,246,238,210,20,132,180,58,190,20,99,4,212,76,95,133,125,178,36,33,94,
170,34,247,193,112,70,232,217,71,135,21,209,233,235,103,68,244,110,6,28,89,142,182,242,
236,65,5,218,75,113,205,47,137,2,148,174,251,162,14,156,105,141,253,143,134,219,177,2,
137,5,65,192,111,193,93,90,143,102,7,179,145,6,75,170,226,90,116,248,50,28,205,81,
53,246,181,172,186,168,10,162,84,114,162,43,105,228,201,184,143,208,117,115,166,164,53,132,
119,107,52,45,122,142,31,46,81,169,200,110,239,86,223,134,176,91,98,120,162,184,233,28,
208,129,172,115,223,191,102,18,18,147,12,204,94,34,17,255,188,151,180,63,54,16,110,165,
14,160,125,184,65,83,216,58,217,4,180,94,241,109,79,199,54,220,244,37,186,157,213,98,
192,198,245,1,73,215,139,167,249,94,112,102,96,126,55,230,255,111,20,139,35,2,80,132,
194,40,138,157,79,64,252,94,85,216,213,246,63,225,203,121,52,119,70,23,175,28,219,23,
47,15,129,63,240,239,162,16,43,148,175,204,84,20,31,243,226,3,19,133,72,107,182,70,
188,146,170,119,211,201,12,144,72,197,150,111,244,123,208,29,250,90,226,39,142,36,131,153,
214,17,68,140,163,130,117,75,134,240,19,181,48,25,154,196,202,201,219,147,127,190,14,198,
92,42,158,110,230,53,122,2,213,175,232,18,126,239,94,91,238,112,141,155,197,198,196,228,
181,155,54,160,11,136,81,43,80,76,68,208,180,193,127,39,139,179,59,119,230,219,186,43,
140,139,72,34,173,19,137,61,24,48,232,26,129,132,139,43,120,241,209,244,83,176,208,149,
63,229,111,18,172,183,173,120,126,90,145,109,254,117,78,86,218,226,45,171,65,95,122,2,
67,219,19,119,61,196,213,35,58,201,182,145,218,145,124,224,140,154,105,176,6,161,56,228,
122,181,115,68,141,80,48,206,11,70,10,58,169,195,116,168,63,29,226,214,74,143,60,157,
229,223,19,245,132,54,175,99,200,184,145,40,181,70,124,199,15,84,47,253,110,101,227,62,
183,2,248,22,137,147,47,71,98,167,36,227,106,12,6,54,98,147,67,126,20,89,241,159,
31,147,28,182,13,117,222,7,74,174,147,14,142,245,3,156,147,173,206,72,229,201,220,52,
131,97,48,20,94,37,8,53,136,8,218,231,114,89,254,82,181,2,61,251,243,65,12,163,
18,18,117,156,73,52,60,55,104,66,180,149,255,208,228,239,128,211,144,39,236,73,181,237,
5,74,174,26,59,158,230,22,249,32,251,182,234,203,102,44,68,164,124,4,163,192,3,96,
134,184,221,170,162,53,177,128,99,135,107,15,87,45,201,200,233,115,244,3,171,98,32,0,
25,173,141,53,57,47,169,167,91,152,142,123,160,7,193,70,119,81,106,245,48,28,221,31,
170,249,178,220,163,177,240,38,19,106,159,28,177,142,119,42,192,57,168,110,6,56,98,94,
184,104,99,131,171,183,15,218,153,19,175,70,27,34,228,135,86,206,247,146,254,136,70,60,
77,255,191,0,153,248,97,192,79,33,62,194,38,50,107,38,129,18,73,154,216,203,39,126,
134,80,110,93,64,164,99,93,8,74,117,46,61,47,183,228,243,73,240,48,185,128,43,172,
30,125,207,234,233,88,51,124,201,40,31,50,160,113,182,69,251,139,192,254,155,56,40,134,
176,157,108,249,86,115,114,193,163,80,170,188,134,82,2,181,25,220,80,101,251,95,218,247,
101,231,0,67,65,214,157,255,173,252,129,21,233,176,93,198,169,59,144,79,203,139,177,206,
115,243,170,79,42,218,117,234,61,125,80,233,251,23,11,203,188,3,248,249,176,77,183,227,
56,108,159,182,30,231,151,76,193,248,169,112,8,194,98,248,194,24,222,214,102,37,48,216,
40,104,86,74,176,124,225,139,226,122,175,194,241,242,206,144,107,168,244,19,65,237,144,196,
127,99,226,26,170,255,152,157,170,68,91,117,247,58,107,1,36,10,148,26,147,177,242,143,
61,219,52,174,68,244,235,213,136,244,67,123,30,56,200,215,93,254,30,102,41,4,19,184,
214,100,211,181,49,54,220,46,249,185,60,171,83,186,141,76,0,73,202,192,101,211,242,13,
118,238,198,19,42,209,53,34,33,208,107,90,70,216,235,2,98,25,193,76,60,165,156,18,
189,184,82,245,69,164,165,142,23,210,249,29,193,213,170,188,34,94,126,238,50,193,183,226,
104,172,152,54,151,33,48,126,161,111,122,173,204,206,133,58,36,95,161,251,151,155,72,233,
143,229,38,69,87,237,111,72,42,184,137,243,81,21,69,116,80,149,104,183,91,2,2,94,
177,167,169,98,81,10,148,104,206,161,244,184,242,160,130,174,92,235,48,199,233,122,177,26,
208,220,253,89,1,12,50,230,182,123,108,23,89,102,63,192,197,34,61,209,164,215,62,123,
56,221,54,128,13,69,2,77,193,14,174,33,64,48,15,60,131,243,223,110,173,138,2,166,
88,191,205,232,134,150,61,74,120,238,42,251,43,33,223,74,218,185,122,3,212,225,105,47,
221,163,134,5,88,213,43,211,83,98,192,245,124,205,89,146,194,158,217,228,224,59,60,200,
39,82,157,196,221,159,130,219,0,159,21,156,167,154,251,139,111,66,153,237,195,173,237,138,
250,36,207,99,219,17,225,140,80,21,38,137,3,94,88,123,208,0,92,48,36,72,9,171,
167,254,142,37,24,182,172,31,103,213,29,124,156,247,11,169,16,76,220,35,122,110,211,15,
98,195,68,132,226,238,250,176,129,39,100,138,139,232,76,150,104,226,109,156,236,133,235,85,
53,203,255,26,133,124,15,99,172,205,191,231,48,91,98,88,67,160,208,167,50,29,72,209,
184,184,31,111,159,209,105,54,139,24,161,91,84,187,100,236,189,77,250,185,101,89,241,230,
152,9,123,25,10,104,161,117,136,97,179,125,21,168,165,135,58,112,172,188,209,20,134,82,
38,201,234,196,175,19,234,13,102,135,241,79,128,61,89,136,101,127,193,117,127,122,250,1,
127,223,143,246,22,80,121,225,38,233,222,224,244,19,34,201,68,107,106,5,255,229,208,189,
246,184,139,56,192,121,171,131,201,120,209,204,67,20,169,237,191,70,186,82,106,254,86,243,
157,198,244,221,179,229,96,77,250,123,21,15,3,167,160,20,183,240,231,147,109,56,203,240,
146,215,232,192,50,86,72,62,158,27,132,12,0,163,163,76,173,40,70,235,66,59,59,84,
45,43,73,106,69,43,204,145,61,112,28,254,148,50,206,249,61,39,227,243,176,59,236,220,
44,15,100,140,173,141,2,147,135,100,86,127,143,242,212,20,187,171,122,185,232,170,14,54,
130,167,43,239,194,27,31,195,140,119,109,252,19,193,86,247,203,236,166,134,110,227,133,214,
4,166,254,171,103,255,223,166,221,65,217,251,172,205,52,105,118,255,154,154,80,204,42,183,
22,165,119,156,153,189,169,235,174,190,0,11,7,134,108,112,151,25,60,37,27,220,168,103,
185,27,214,128,201,61,48,121,20,90,164,24,225,99,98,66,62,191,147,158,117,36,72,33,
38,143,63,230,147,253,166,208,234,151,183,23,134,90,247,237,99,77,165,181,222,247,49,178,
174,79,83,207,55,146,226,234,23,100,243,6,77,43,77,211,181,38,10,118,86,79,166,63,
136,153,28,18,216,224,109,164,72,53,194,23,90,60,231,142,106,211,252,2,181,8,142,114,
61,251,10,125,244,34,179,156,244,98,106,255,12,86,161,167,146,234,48,132,154,179,25,184,
181,222,34,218,233,184,2,223,95,201,51,202,117,182,99,213,125,237,28,20,99,192,71,186,
154,34,136,7,255,226,124,79,109,204,175,148,237,200,11,80,141,222,247,65,75,16,31,202,
155,10,245,225,242,162,197,124,67,140,229,250,99,66,247,44,5,138,235,134,52,38,88,175,
118,245,108,75,229,218,114,8,147,108,48,153,243,143,139,140,60,2,207,210,132,219,177,90,
121,113,106,51,125,28,55,168,236,90,100,246,84,125,28,187,249,247,209,199,252,153,23,143,
161,74,198,63,66,74,114,60,217,20,99,95,44,111,121,187,127,247,118,131,195,49,196,183,
108,241,109,125,137,161,130,46,160,154,11,103,47,145,213,102,219,13,56,88,72,114,96,56,
82,177,17,155,235,249,223,167,64,151,88,151,64,190,57,110,128,111,190,201,21,106,152,164,
217,188,241,227,235,205,185,12,151,152,70,235,192,85,68,66,224,239,172,48,151,164,22,208,
136,224,16,50,32,150,198,238,85,200,3,192,115,246,160,170,117,196,219,19,32,188,147,237,
17,193,249,220,77,96,73,103,91,139,231,183,115,250,214,39,78,237,201,18,59,136,160,111,
217,140,22,69,27,219,157,39,63,247,217,201,111,233,41,100,69,237,120,145,110,42,16,191,
206,97,249,7,27,213,52,20,118,227,126,138,108,243,116,16,183,219,32,90,108,72,245,153,
242,64,133,80,26,125,49,18,207,237,177,103,106,137,103,0,208,4,148,143,228,255,180,39,
221,117,86,217,17,98,21,247,74,46,175,226,159,103,92,44,42,134,73,140,105,180,87,193,
245,243,38,241,89,211,115,89,180,151,196,166,243,3,166,0,108,181,150,221,11,77,18,43,
74,11,249,47,117,28,16,77,29,214,26,155,1,153,104,159,150,88,187,237,136,78,242,23,
199,12,212,34,52,46,243,150,159,221,93,187,158,54,112,179,195,51,50,62,14,94,139,39,
231,36,30,78,212,46,193,16,234,189,251,173,134,51,94,146,186,221,1,212,155,208,107,174,
27,204,221,192,166,60,15,250,55,19,116,37,252,192,189,128,4,25,130,87,69,123,118,232,
129,200,192,90,95,45,237,164,185,122,70,82,123,91,118,1,47,232,114,116,230,9,20,78,
253,121,4,76,21,101,69,251,130,194,147,17,149,144,91,173,37,213,31,207,72,181,218,51,
128,5,11,240,178,49,99,34,163,153,9,212,70,218,78,241,169,137,235,205,43,73,128,82,
120,13,235,164,122,160,107,96,239,207,63,9,214,39,167,170,183,210,22,121,133,157,255,40,
28,159,113,17,212,216,198,191,149,145,77,216,72,138,79,165,1,74,59,147,7,93,231,249,
231,94,196,15,127,87,182,51,225,226,58,19,199,159,27,247,239,200,47,237,115,212,60,116,
23,148,190,102,245,180,121,77,241,86,98,30,225,175,10,226,24,125,179,207,187,157,192,159,
8,108,61,112,20,239,53,16,220,245,194,160,16,132,205,178,9,104,211,121,155,24,218,129,
238,246,171,35,113,144,114,57,220,112,150,100,174,101,124,36,204,199,152,140,91,100,156,53,
2,71,43,117,32,132,114,152,200,17,100,17,111,18,120,128,197,7,113,73,231,111,49,195,
185,236,41,122,117,206,116,224,120,209,227,0,79,211,68,117,102,23,251,72,99,180,203,64,
245,39,144,121,178,24,7,183,134,94,145,72,43,140,116,86,241,78,221,132,252,37,166,196,
32,116,205,138,93,55,190,146,153,251,178,24,136,153,140,68,40,43,125,99,179,235,175,56,
84,196,150,111,185,27,1,62,158,32,172,242,210,2,147,243,83,71,239,200,56,46,85,130,
161,219,6,64,128,211,204,72,155,147,86,161,190,121,209,182,230,63,118,11,199,175,215,236,
14,58,124,47,36,29,18,120,208,196,222,217,3,162,60,182,233,72,35,242,63,54,98,8,
90,174,136,10,212,222,111,162,43,225,118,61,190,162,230,253,23,118,150,221,91,21,19,146,
218,107,115,244,226,14,42,20,105,175,232,199,110,2,247,85,192,69,62,250,183,157,205,73,
45,124,117,163,109,216,42,196,164,159,70,193,255,34,13,31,81,87,92,145,156,158,13,14,
170,155,115,239,172,52,97,87,208,40,106,254,203,139,231,152,91,9,44,2,192,91,245,188,
174,107,18,208,251,145,9,59,79,115,182,58,112,118,175,64,21,185,161,169,235,186,236,18,
46,223,130,13,89,234,161,162,133,69,234,239,94,2,138,109,186,56,57,4,68,67,68,92,
18,47,190,48,94,130,121,141,40,144,50,160,16,29,146,184,220,1,147,233,200,204,204,68,
181,147,138,103,186,147,146,240,85,74,64,191,245,131,229,58,154,132,238,75,170,193,177,163,
52,97,247,139,237,92,25,30,35,148,110,174,163,220,174,83,227,24,38,104,71,34,41,109,
27,33,23,200,46,65,20,223,196,114,252,52,71,93,95,205,229,132,161,210,28,23,44,88,
123,16,67,196,244,100,36,156,234,239,206,3,6,65,202,11,99,15,77,224,9,53,13,189,
121,137,64,135,51,121,72,171,8,190,85,94,156,238,6,139,24,201,197,185,208,188,168,19,
101,228,11,5,196,138,194,247,3,242,164,189,88,6,121,14,188,235,15,113,185,199,33,152,
35,138,65,128,170,251,42,141,242,114,173,216,215,122,72,134,164,155,3,181,120,59,169,164,
23,3,156,45,22,243,154,33,49,202,89,80,169,193,15,83,26,239,14,191,128,57,112,16,
228,255,23,223,5,60,192,54,16,237,33,199,20,213,214,151,202,2,231,165,86,166,178,241,
40,249,167,65,67,233,67,48,128,37,127,65,10,98,176,151,9,133,165,107,39,145,111,92,
18,7,73,52,220,42,8,141,61,160,248,248,252,234,244,124,234,138,157,151,117,85,207,136,
57,65,25,231,202,50,133,72,146,219,88,168,56,169,28,110,157,111,236,179,125,20,120,185,
212,114,37,76,54,137,251,191,77,41,49,82,211,65,198,207,55,59,188,101,197,36,112,17,
223,243,147,134,244,68,207,158,13,118,124,225,205,184,8,76,110,15,139,44,72,242,69,197,
58,111,200,227,168,229,110,143,89,5,98,237,38,90,68,139,102,40,49,129,141,167,85,179,
93,0,227,85,227,209,74,197,55,28,145,15,229,122,132,96,151,54,47,170,254,219,123,192,
86,147,97,7,153,18,99,161,47,145,178,1,76,144,135,204,43,50,113,34,79,85,235,115,
134,87,112,147,161,195,110,204,140,58,156,112,252,85,47,64,177,214,46,145,98,175,164,135,
79,31,36,43,185,109,246,252,205,45,7,196,140,141,217,91,48,181,38,5,164,105,231,141,
110,222,91,154,153,84,42,89,47,121,33,156,8,215,38,16,156,90,42,39,69,204,209,132,
46,49,59,126,75,34,149,225,220,67,121,196,182,123,202,105,62,50,196,140,22,133,193,254,
249,211,8,54,4,219,182,28,24,168,36,239,16,147,144,250,88,141,25,232,230,97,217,186,
85,234,30,73,119,173,97,168,191,5,177,107,105,131,24,27,23,92,70,10,191,1,159,128,
199,202,88,196,162,155,213,22,192,70,174,80,107,122,117,147,163,48,252,78,214,108,241,190,
123,107,180,66,59,31,97,52,161,9,71,162,232,137,78,1,30,118,81,46,96,168,168,166,
87,148,189,207,39,201,160,181,52,42,110,159,107,5,46,99,148,21,118,170,132,113,181,223,
246,209,207,101,208,133,169,22,115,254,40,45,93,176,232,11,112,83,188,197,52,25,36,135,
136,246,118,245,154,63,205,4,10,251,52,103,168,8,197,59,139,251,246,232,134,139,187,216,
240,123,155,210,92,45,58,200,168,195,82,195,160,10,157,33,10,139,236,169,82,106,126,114,
96,29,104,29,125,250,32,124,140,35,61,255,231,50,111,195,228,82,251,139,85,247,212,161,
25,2,246,31,133,202,178,4,192,4,91,254,218,64,226,203,18,107,106,244,67,31,216,232,
6,150,197,98,0,175,75,10,101,94,70,236,191,136,144,206,221,51,91,142,102,95,154,15,
97,88,247,122,98,70,31,128,159,122,251,95,188,19,18,68,195,188,102,12,159,203,177,113,
60,225,222,80,242,140,69,21,224,61,179,7,28,25,125,54,159,244,100,6,42,159,30,154,
211,231,44,179,76,239,123,44,217,139,253,42,44,185,169,67,231,123,196,82,246,56,6,68,
227,151,130,27,127,62,2,222,95,148,156,180,120,78,77,86,120,238,133,205,152,63,90,138,
239,110,87,6,183,136,65,28,206,161,211,49,120,166,248,72,134,89,9,159,54,229,225,133,
254,104,169,238,205,40,10,242,220,217,198,238,55,106,60,189,248,223,212,234,161,189,129,67,
213,173,254,73,168,173,236,116,182,223,0,74,49,138,33,106,238,184,106,49,136,255,140,83,
179,72,248,197,208,49,247,17,179,56,108,153,17,223,42,62,22,121,187,183,39,208,10,95,
143,61,105,203,33,95,143,114,224,111,118,5,90,95,134,202,14,71,1,36,208,230,67,157,
1,133,76,145,223,37,213,136,228,156,202,167,148,244,153,82,195,194,126,204,157,11,235,136,
54,245,184,226,214,154,161,177,171,109,224,137,44,146,188,193,187,144,24,49,65,138,161,1,
230,8,86,126,197,2,246,240,28,115,53,209,84,86,146,56,35,91,220,252,122,105,228,39,
253,52,210,151,58,8,109,239,23,190,164,115,79,97,127,75,146,61,88,197,11,247,70,111,
50,149,145,167,228,133,34,232,100,212,44,140,14,62,149,59,97,88,185,20,65,20,221,169,
163,169,91,101,153,141,30,114,76,233,4,49,2,56,24,204,99,135,42,168,172,161,63,75,
73,171,217,248,86,165,186,130,173,4,208,101,17,219,182,66,110,147,70,61,252,176,89,170,
157,218,175,87,19,199,249,11,226,156,27,216,162,0,119,129,97,98,103,131,227,39,152,75,
122,214,6,98,253,43,125,58,194,194,75,110,164,136,223,73,56,98,231,5,110,240,48,199,
143,171,151,235,84,155,118,153,222,197,211,235,55,49,235,238,174,5,156,83,211,228,252,46,
167,249,74,227,111,252,60,36,114,205,117,0,80,220,72,194,37,50,61,184,23,163,236,187,
146,172,121,222,221,32,83,111,64,233,141,198,152,34,23,189,161,155,111,199,100,174,199,60,
106,152,71,186,249,154,116,55,233,213,69,67,203,172,148,232,200,20,137,90,19,60,194,254,
184,212,156,237,78,224,187,66,225,101,144,25,119,194,179,69,253,89,116,193,206,186,244,219,
204,47,9,50,122,23,204,29,249,101,254,200,146,230,190,48,102,168,138,226,147,60,234,233,
28,40,215,143,102,5,253,130,123,20,110,86,176,37,90,147,234,157,79,165,97,161,21,130,
152,131,36,242,87,97,115,56,76,96,101,8,25,92,70,249,224,2,46,132,189,217,41,95,
2,221,177,121,254,212,221,125,43,67,49,245,153,173,222,24,73,135,204,234,192,156,57,163,
205,213,149,100,120,199,244,125,89,14,197,103,108,240,56,232,155,191,172,119,32,67,151,218,
87,213,68,165,192,224,164,242,73,235,54,255,54,162,71,19,223,32,104,152,29,17,48,172,
99,12,206,131,178,41,20,242,25,31,7,18,241,132,166,34,46,137,237,252,56,236,41,124,
1,115,14,162,85,204,115,131,60,60,157,215,234,83,35,81,55,18,198,249,44,165,192,179,
230,44,244,29,196,111,43,25,244,187,218,207,97,10,116,251,119,202,208,228,133,120,2,45,
33,84,155,163,107,16,63,161,56,196,55,118,244,230,248,175,246,45,69,58,134,121,120,23,
208,123,93,224,209,203,195,65,39,68,125,91,250,133,130,157,242,230,229,130,40,183,127,238,
223,230,163,240,113,82,60,148,37,224,96,127,220,130,127,68,251,174,37,201,42,110,107,191,
48,230,183,85,171,23,231,59,33,65,170,222,106,16,109,68,207,22,224,140,162,13,44,6,
148,150,111,229,76,174,148,27,84,221,49,73,8,226,141,227,91,133,105,27,206,40,234,60,
186,142,218,132,186,27,146,115,41,69,171,205,57,224,144,189,140,57,193,68,155,160,241,167,
207,142,152,1,145,166,97,218,10,13,8,40,239,165,41,230,54,201,42,106,169,249,110,81,
35,139,155,110,110,214,75,108,4,160,24,7,3,75,189,167,74,124,125,92,229,44,82,88,
183,81,153,242,134,2,130,80,13,232,249,183,156,192,167,104,143,228,71,61,31,92,41,206,
93,173,230,187,189,75,104,30,207,42,22,218,167,251,89,17,125,218,38,14,204,87,22,31,
177,225,217,239,42,19,13,219,143,196,241,222,18,170,122,130,169,228,125,131,248,34,169,237,
48,193,6,213,95,239,13,8,193,226,202,136,192,184,205,45,24,58,81,49,226,182,11,110,
223,185,183,95,251,115,211,7,152,159,168,70,104,25,148,93,67,126,168,213,98,249,108,189,
202,213,139,219,218,75,147,190,53,56,51,187,254,119,200,158,200,221,36,195,4,87,189,46,
56,183,201,210,42,180,93,10,128,71,11,40,95,1,209,23,146,206,108,85,32,134,1,61,
28,85,98,183,222,65,31,88,16,213,201,218,220,50,40,178,202,36,121,128,167,244,12,33,
66,158,3,13,38,30,209,47,41,99,66,100,118,219,61,164,158,11,114,36,178,224,249,47,
65,148,39,60,218,133,64,19,173,69,61,149,120,217,49,98,211,185,156,181,30,127,212,31,
244,177,65,108,97,44,50,109,204,71,150,194,167,43,239,10,96,19,125,107,228,39,115,130,
251,219,235,248,189,105,100,82,148,139,231,209,206,131,108,104,54,171,141,56,15,95,195,72,
8,86,205,251,59,251,225,77,248,175,104,12,116,133,232,205,94,251,165,199,251,52,8,40,
97,176,203,93,28,73,32,226,49,25,166,155,218,209,192,57,47,157,75,90,165,15,100,23,
145,238,75,195,202,204,22,202,222,32,163,249,136,231,66,99,159,172,186,103,233,203,208,128,
91,46,32,194,27,140,216,153,90,40,234,110,214,182,189,103,86,72,97,213,195,45,211,250,
225,56,207,131,166,250,198,34,95,144,190,3,175,168,224,194,82,178,15,159,222,224,90,100,
128,65,112,79,
};

/* whale50: 5330 bytes */
static const uint8_t lva_whale50[5330] = {
76,86,65,49,2,32,50,0,50,0,36,0,83,0,32,0,8,0,0,1,210,20,0,0,
0,0,0,0,88,38,154,45,0,0,0,0,243,185,133,22,245,193,117,44,245,190,124,72,
246,193,120,101,94,69,76,255,243,185,93,126,251,195,183,127,244,185,94,154,169,114,67,255,
245,177,85,187,246,199,168,161,248,157,76,232,246,197,99,203,247,207,160,188,252,164,185,202,
251,154,77,255,251,167,61,255,247,203,108,229,231,180,97,254,253,183,78,255,253,167,185,231,
248,214,165,224,254,197,92,255,253,180,144,255,254,177,174,255,254,213,103,255,254,166,198,255,
252,207,146,254,254,213,175,255,255,205,198,255,254,236,192,255,210,110,43,31,14,70,72,211,
241,102,109,86,44,3,104,231,150,142,164,222,235,28,41,160,96,245,181,146,186,22,221,205,
68,246,232,21,169,102,194,204,252,42,142,33,104,54,76,192,38,61,194,248,197,245,202,136,
180,137,52,233,14,235,148,33,173,77,18,250,19,137,70,186,62,85,82,126,22,204,229,160,
105,234,182,121,98,115,156,83,93,20,212,151,230,229,174,69,30,131,0,169,29,2,216,13,
30,101,209,138,91,48,88,83,69,231,150,154,142,81,185,238,251,212,2,22,197,194,201,48,
245,142,69,208,104,99,88,74,157,242,53,161,45,195,163,172,169,145,250,117,223,217,61,104,
237,2,164,173,142,204,116,226,183,92,195,49,253,209,158,51,77,25,172,157,243,249,103,152,
157,81,120,83,162,116,199,214,81,245,224,145,134,213,12,165,207,229,12,215,46,120,250,167,
135,108,140,110,217,233,6,170,192,69,156,109,5,133,92,174,189,105,178,208,134,47,130,11,
191,185,98,71,246,157,191,24,91,223,198,35,11,33,236,165,150,90,86,244,255,137,98,118,
193,209,91,244,122,55,87,245,225,145,148,14,214,119,197,248,245,6,51,250,72,213,230,35,
152,10,51,117,95,18,212,46,191,148,2,225,90,40,172,118,255,140,245,223,29,31,163,133,
56,34,90,250,55,138,106,145,8,136,247,228,204,117,51,193,103,205,253,47,187,139,158,93,
35,241,166,219,34,37,167,159,94,191,68,55,124,201,100,119,57,3,225,26,121,9,154,185,
159,87,86,95,150,248,39,247,16,50,221,171,209,141,159,70,101,187,76,218,29,110,143,16,
165,144,114,90,11,31,21,180,249,84,101,10,189,65,108,2,48,244,98,131,206,168,124,63,
92,116,103,13,216,93,164,232,181,215,62,78,193,95,204,252,231,89,252,169,246,11,112,249,
77,110,33,21,98,47,87,138,225,213,166,167,12,151,85,69,180,209,11,247,158,82,212,100,
198,155,135,202,134,216,236,38,112,50,213,42,62,13,72,190,111,23,80,183,16,45,3,247,
196,200,186,63,173,165,243,178,28,252,82,50,16,183,145,28,150,102,225,220,216,233,30,252,
22,167,80,38,124,147,82,186,4,167,4,163,161,251,175,38,18,25,46,201,46,40,5,55,
219,184,89,34,162,94,57,45,48,5,94,247,242,26,105,227,55,161,189,44,141,243,86,164,
157,230,136,75,113,150,231,116,97,94,139,225,185,159,73,73,174,107,46,11,185,202,79,198,
95,216,153,115,254,19,107,27,16,41,70,101,243,213,202,230,225,3,34,118,211,128,6,182,
137,135,109,199,61,254,113,57,140,181,158,190,120,252,209,224,76,48,106,241,205,180,44,189,
58,98,88,207,113,204,190,194,115,179,67,197,117,7,97,140,78,32,188,253,158,7,107,236,
34,227,24,250,120,210,171,233,231,55,36,13,232,255,250,80,45,133,95,136,61,165,104,7,
246,149,117,95,163,158,138,129,231,160,147,199,131,38,210,68,138,246,244,228,81,134,7,129,
5,160,89,60,21,210,156,62,195,181,161,47,211,169,187,137,219,223,44,43,98,71,202,109,
28,28,230,169,120,2,96,251,215,189,111,65,73,179,251,25,117,69,247,115,174,107,75,202,
95,115,85,82,31,74,124,56,3,102,114,47,113,205,195,58,211,114,180,135,214,2,134,110,
92,92,141,105,235,209,48,182,200,57,57,34,134,169,105,246,60,189,247,120,136,196,72,202,
81,175,119,239,144,201,79,154,143,4,101,28,17,30,29,159,190,148,158,230,90,71,187,170,
65,255,219,33,202,0,104,213,212,213,86,192,138,116,132,102,173,208,17,79,230,8,71,245,
95,128,182,171,227,28,102,86,252,143,137,52,65,213,12,147,53,81,46,97,35,84,33,26,
25,101,19,169,37,210,85,253,182,123,141,5,216,39,3,238,99,67,164,153,227,8,55,245,
121,189,122,233,253,145,5,229,54,120,6,178,59,165,129,68,134,200,17,65,211,56,22,224,
39,215,67,237,123,242,235,88,133,220,102,44,132,1,79,207,71,10,74,197,104,95,93,106,
7,244,116,160,137,252,193,120,255,140,206,181,207,204,235,212,80,81,252,234,216,115,175,108,
242,226,215,101,203,132,17,223,83,37,114,224,222,43,247,224,135,187,255,51,245,249,66,248,
183,68,195,249,90,116,137,77,161,235,47,171,151,181,64,196,214,119,87,182,28,68,59,137,
44,226,9,186,147,9,196,92,229,39,228,127,154,18,173,207,183,131,106,100,173,251,233,145,
255,52,89,57,242,172,152,215,160,50,37,131,231,168,93,53,183,30,8,125,25,146,134,122,
12,254,59,26,117,237,168,39,231,21,54,189,163,52,178,128,82,211,172,40,11,162,188,80,
36,201,156,23,170,104,71,255,217,139,25,129,46,95,219,120,122,18,209,101,132,252,104,191,
106,37,146,184,220,17,244,219,200,156,197,196,100,213,150,149,211,170,237,79,230,251,132,80,
163,240,169,11,76,76,227,74,215,222,193,251,8,33,227,72,62,170,214,217,105,24,21,203,
115,107,90,227,248,137,220,150,213,124,124,231,53,8,195,219,169,5,102,105,187,107,160,253,
48,230,184,144,116,220,14,39,110,229,214,225,21,20,212,203,134,138,3,254,213,149,18,110,
228,93,160,208,197,109,124,88,48,83,230,158,37,200,241,35,160,96,81,217,245,76,138,71,
129,131,54,168,129,129,201,146,245,64,32,155,166,111,182,67,251,139,200,219,1,225,218,70,
237,76,163,105,36,128,183,245,64,35,223,13,172,222,225,227,183,120,117,98,91,63,184,174,
119,22,196,148,79,21,7,179,158,50,177,123,115,252,142,96,136,145,235,102,251,228,69,194,
24,37,36,4,88,246,13,150,161,76,46,110,14,90,199,134,169,1,80,179,16,69,193,65,
8,24,175,20,63,255,111,167,182,248,149,22,253,248,161,208,89,151,175,23,148,137,25,242,
231,183,156,183,94,181,125,83,152,184,71,73,95,5,43,199,191,158,49,29,113,52,17,249,
251,18,68,67,229,191,192,217,160,22,165,61,226,178,94,28,178,60,123,212,4,153,19,51,
152,0,246,223,87,250,78,156,51,72,132,105,202,220,213,183,91,135,177,4,225,112,163,248,
54,184,87,161,18,165,98,75,1,45,1,166,94,169,148,236,145,247,185,174,208,249,151,54,
201,219,177,47,92,86,224,96,250,220,13,87,224,33,26,173,55,131,132,2,152,210,72,129,
38,175,200,74,241,70,243,118,77,179,17,87,206,181,60,162,194,252,236,124,93,135,97,255,
123,117,195,39,191,21,124,133,101,185,88,138,155,70,138,209,103,211,169,215,223,42,234,16,
26,149,12,70,147,99,207,226,153,185,200,241,73,221,238,51,213,74,148,249,189,231,27,225,
231,25,12,15,93,67,148,204,111,156,142,226,225,166,1,153,219,92,64,62,105,84,114,135,
70,195,143,32,102,226,222,251,221,60,239,61,238,26,203,34,43,221,138,220,208,194,106,62,
182,163,43,45,205,204,200,128,184,211,211,180,71,175,136,141,111,90,113,62,74,104,30,38,
87,216,234,23,38,67,185,218,183,106,225,53,134,221,107,32,76,40,178,173,187,245,189,188,
202,194,161,87,95,211,250,223,125,9,43,13,77,117,50,73,77,3,84,90,36,230,28,35,
5,115,31,21,79,196,153,7,212,98,107,240,32,78,105,239,231,172,176,137,248,18,180,14,
157,209,52,90,209,27,249,154,162,50,241,181,45,121,72,45,118,194,123,154,11,236,201,9,
168,199,40,149,73,133,76,198,61,254,75,173,178,35,239,198,224,218,31,133,111,187,249,92,
61,180,219,187,109,144,105,39,81,233,68,75,164,69,165,154,62,210,28,255,67,205,126,241,
255,66,208,56,5,154,66,44,16,246,86,239,177,113,49,6,30,27,186,94,171,77,193,103,
19,102,224,204,187,254,138,48,161,102,2,40,129,241,236,85,135,120,144,75,66,107,210,221,
99,240,3,28,144,12,210,129,27,92,173,198,55,13,114,245,76,177,217,187,37,171,198,191,
31,252,20,27,188,232,31,0,90,240,112,73,146,35,153,119,210,67,141,65,39,71,152,234,
101,145,42,81,128,236,205,100,151,7,53,168,43,34,211,194,129,46,111,208,78,37,177,152,
186,203,14,114,10,119,38,210,220,130,131,246,178,77,168,202,53,147,233,172,162,166,103,182,
161,16,224,1,217,19,171,203,0,62,114,131,155,103,164,233,83,8,89,46,73,59,75,79,
89,40,192,12,219,178,65,255,195,11,91,166,116,154,186,133,4,103,29,203,87,86,114,166,
84,166,224,162,108,29,18,33,231,33,218,240,227,98,176,108,239,33,30,148,23,186,54,157,
83,24,210,144,38,141,184,255,39,248,55,76,215,111,218,102,232,7,228,129,229,110,104,173,
107,180,163,84,11,216,9,197,95,197,124,38,76,173,80,173,17,21,151,101,93,119,188,191,
75,60,218,159,248,84,74,104,250,84,7,70,134,219,241,116,13,162,242,118,162,235,213,39,
62,16,117,2,224,226,90,107,16,27,80,104,115,27,109,191,58,92,54,57,61,26,229,69,
204,250,44,188,37,86,19,175,110,69,248,18,99,53,85,61,195,24,132,212,210,106,50,59,
84,86,254,164,176,145,121,80,63,176,203,251,193,24,22,60,242,154,252,123,211,171,13,215,
164,185,216,50,151,148,241,94,237,214,16,228,74,228,224,241,170,41,243,197,25,208,227,83,
116,232,156,31,33,164,238,142,61,125,225,4,152,210,82,29,101,138,138,110,169,49,239,239,
82,246,197,228,135,71,208,203,166,221,6,164,161,32,30,116,213,89,70,82,162,200,49,154,
236,133,238,29,134,212,69,86,212,175,246,169,209,182,24,176,74,100,35,250,121,156,112,21,
211,58,84,70,183,57,33,221,125,143,12,85,183,227,58,86,213,178,9,31,21,133,47,181,
28,83,51,158,92,173,255,150,66,57,159,89,160,205,162,209,124,53,249,28,97,63,253,64,
242,36,76,200,134,218,236,71,180,34,11,251,27,74,112,178,215,34,232,212,37,68,250,193,
13,142,129,16,242,132,251,105,69,132,49,147,252,102,72,134,88,114,59,59,215,209,28,150,
67,13,212,211,84,123,174,145,239,189,97,157,174,14,138,236,191,72,214,89,4,246,178,234,
143,142,8,250,208,124,7,146,157,117,145,184,106,90,173,157,103,65,52,39,95,233,122,222,
88,53,238,20,43,247,141,53,48,154,126,60,232,85,56,76,42,78,169,240,74,161,230,5,
74,129,60,71,37,180,49,31,57,219,240,194,243,164,58,1,52,154,113,27,248,171,184,103,
246,135,154,115,158,99,191,1,197,243,50,140,199,167,169,45,255,203,80,34,21,116,34,60,
51,176,144,31,161,33,178,53,17,1,200,51,215,221,164,173,60,255,114,21,196,74,164,41,
201,195,120,117,111,164,15,34,123,166,48,97,188,152,88,40,182,1,199,97,224,177,48,107,
225,233,199,255,61,22,213,37,14,44,43,103,235,45,44,105,56,172,37,87,55,56,246,147,
134,22,222,232,156,139,207,178,59,124,154,45,109,117,198,58,170,179,143,59,152,180,156,54,
168,133,6,205,13,82,123,10,152,117,148,167,85,18,94,99,100,14,242,188,118,231,231,48,
204,136,176,31,133,219,223,86,112,230,172,69,89,124,199,31,60,78,239,240,121,207,227,11,
147,239,177,121,64,255,172,209,254,123,250,248,139,98,150,29,252,182,70,132,203,240,137,85,
232,62,22,130,33,206,210,231,140,149,218,145,147,85,127,246,83,97,112,244,61,158,87,187,
198,137,174,117,48,219,158,39,172,224,220,13,39,81,29,203,210,247,170,61,165,87,224,67,
181,235,46,108,248,11,66,161,80,98,219,229,42,34,134,23,111,213,231,77,92,74,117,247,
126,214,216,247,242,202,211,102,209,38,63,222,192,113,50,208,184,40,156,24,115,244,74,219,
160,168,95,18,116,102,30,183,121,151,81,27,244,30,142,228,242,73,39,181,8,149,111,50,
208,39,31,109,69,82,94,195,123,7,102,191,174,104,205,244,22,95,37,108,144,34,157,67,
93,205,245,36,211,229,32,245,95,6,73,123,196,245,57,116,15,157,155,84,76,124,89,186,
55,0,255,161,211,179,243,126,247,73,167,178,255,156,116,224,168,250,222,41,83,252,95,164,
224,191,233,137,194,189,20,109,96,33,32,156,184,126,160,132,136,120,193,180,45,205,160,128,
148,221,130,63,77,34,243,160,47,159,219,255,228,19,0,231,69,143,108,230,126,115,169,6,
8,135,194,208,118,27,118,9,212,28,80,194,39,4,14,169,60,156,167,34,10,26,23,189,
20,164,222,101,10,171,147,112,129,250,35,235,202,17,207,234,100,139,61,94,112,178,190,131,
6,221,210,120,93,228,170,190,203,106,223,230,223,227,205,217,39,51,203,130,76,237,16,239,
164,65,132,126,218,117,127,188,115,106,250,153,170,101,239,175,78,39,61,187,112,121,38,8,
205,152,185,238,132,3,144,80,101,234,219,102,150,117,144,3,193,37,194,183,177,11,187,253,
240,88,88,8,25,17,194,209,18,117,211,120,98,71,107,7,39,8,246,121,181,94,231,197,
103,212,108,191,133,187,118,44,16,172,90,222,35,120,75,93,41,207,19,147,154,167,56,87,
213,82,21,255,234,132,218,210,223,251,48,204,118,198,58,45,117,23,183,64,224,220,195,143,
179,143,184,48,225,243,149,57,97,202,211,36,147,167,224,92,66,55,75,212,46,109,125,250,
127,58,41,24,191,103,97,43,62,227,29,195,52,6,36,219,190,49,195,202,191,236,108,204,
163,29,182,12,173,227,22,72,77,8,152,121,214,176,99,77,215,253,47,193,185,134,146,172,
220,20,165,190,110,193,79,36,5,25,142,30,148,249,150,136,13,193,18,107,255,211,5,73,
110,107,162,208,60,213,108,88,3,38,6,138,189,117,151,221,58,204,143,193,52,8,126,122,
102,174,8,132,224,68,67,98,14,138,18,171,219,218,222,161,148,177,250,152,205,209,197,166,
213,49,81,96,109,64,20,251,243,142,135,151,51,38,57,111,42,190,220,119,79,35,182,215,
112,211,2,16,41,86,36,152,177,105,213,76,243,192,183,79,197,165,241,171,7,181,18,209,
22,126,196,235,228,186,202,36,194,116,131,144,8,183,144,75,78,208,23,223,180,92,110,173,
244,101,52,126,90,216,151,193,232,116,69,118,115,140,1,125,45,117,217,104,45,75,111,219,
242,184,157,111,167,167,212,234,195,124,223,190,107,26,198,180,240,127,186,107,167,0,18,137,
27,205,47,79,41,119,197,132,226,251,168,168,36,176,145,221,155,164,160,177,158,210,121,15,
54,175,251,196,66,49,93,55,116,147,74,29,111,62,220,108,62,194,125,29,191,143,220,136,
153,112,210,140,8,91,250,77,231,234,239,95,201,111,109,244,249,18,77,215,115,230,3,44,
81,154,126,222,243,228,39,11,243,92,95,152,209,181,105,140,169,112,103,219,214,108,61,117,
70,170,155,250,85,30,7,100,239,107,193,133,147,175,181,183,58,57,44,227,94,69,178,37,
54,197,129,217,222,89,119,18,122,244,75,175,130,100,139,38,85,75,236,215,45,190,221,51,
65,187,159,202,206,47,2,119,220,194,19,209,63,151,117,93,109,99,209,39,201,53,247,105,
113,45,153,145,89,140,65,25,223,102,238,126,101,64,130,229,13,230,21,181,20,9,231,91,
37,18,106,43,108,218,176,207,11,146,71,45,17,65,198,152,240,225,222,185,191,180,169,140,
175,156,105,144,12,188,182,7,255,5,39,122,100,33,240,80,111,101,34,93,99,5,246,114,
48,93,179,233,166,43,127,248,55,78,137,120,226,149,247,136,248,132,47,67,70,253,211,113,
241,241,197,92,104,4,236,218,199,138,97,234,6,10,170,127,89,29,21,73,205,39,39,169,
215,237,198,223,169,174,7,199,181,144,17,93,48,215,60,223,72,107,71,116,186,187,32,24,
222,35,166,25,135,102,248,103,53,27,163,142,220,246,118,81,252,205,204,221,167,168,73,192,
100,76,123,186,106,19,164,137,226,206,64,163,184,217,220,79,36,190,94,203,216,233,233,105,
157,6,7,186,71,144,125,163,12,67,245,205,232,230,131,49,222,244,253,94,224,226,29,194,
218,165,20,222,249,219,234,181,77,207,246,35,188,146,138,229,29,183,153,53,137,61,133,208,
144,33,141,139,178,29,4,254,120,116,104,224,108,125,141,79,104,118,60,16,122,228,63,199,
62,186,94,96,214,58,147,18,188,74,223,118,15,243,207,242,193,208,28,69,51,209,154,92,
50,188,97,2,171,124,87,243,13,25,197,109,128,78,103,210,249,127,65,61,176,1,111,61,
34,187,54,150,63,87,198,130,205,160,240,3,103,247,183,170,44,3,116,184,148,56,115,61,
69,10,251,118,147,26,226,91,240,94,159,199,68,100,196,55,26,204,51,52,217,185,11,221,
114,130,252,209,66,186,119,156,251,204,164,83,73,47,19,157,162,130,102,29,123,12,136,14,
113,92,240,211,18,212,115,100,224,117,210,189,174,205,15,225,79,162,197,248,225,125,117,126,
43,233,179,121,202,11,175,110,101,207,118,196,152,251,148,243,236,130,235,244,193,13,193,4,
103,246,51,42,17,216,196,232,91,241,135,75,80,227,227,250,53,231,22,77,197,242,40,27,
46,229,2,237,238,251,190,85,180,30,23,139,10,43,162,36,3,87,7,119,97,6,234,142,
90,85,219,44,165,134,168,172,187,53,172,129,62,46,81,70,224,64,227,119,173,245,64,192,
220,39,206,187,219,151,156,252,245,209,80,130,64,31,115,139,2,1,255,200,226,247,36,249,
178,67,202,125,238,3,28,71,161,44,213,47,127,4,176,204,226,118,65,100,248,230,251,71,
87,17,26,157,179,104,51,173,127,0,206,14,192,149,181,175,30,41,85,140,82,90,81,36,
70,95,251,253,4,116,77,247,225,210,43,86,246,34,49,81,189,239,198,248,47,210,251,36,
209,143,228,181,121,36,17,254,120,192,145,134,24,232,230,248,165,112,74,77,254,60,229,44,
163,36,23,77,174,21,151,31,36,133,52,249,69,231,236,114,162,79,166,249,67,188,178,39,
193,56,57,250,255,119,20,19,186,181,216,102,2,203,20,14,249,152,9,125,76,59,187,197,
118,23,47,77,172,59,22,235,87,42,250,15,147,147,198,131,165,111,250,190,149,59,114,239,
21,154,29,195,155,75,249,229,137,209,65,172,179,54,248,167,43,25,64,236,213,42,236,52,
10,199,221,217,159,168,61,63,162,151,118,216,169,208,63,202,212,209,56,144,207,174,80,105,
133,73,54,136,151,165,2,139,67,191,48,247,59,60,94,81,135,78,91,51,200,126,101,45,
106,243,182,176,229,4,248,44,203,51,46,73,70,201,52,226,165,59,23,11,42,89,148,164,
201,99,105,208,166,251,150,2,32,122,199,45,180,190,86,108,34,88,59,5,120,218,129,146,
70,80,96,238,131,62,154,147,161,138,239,24,77,179,18,21,74,197,61,207,59,91,236,19,
197,220,123,120,202,16,20,51,207,32,21,69,10,153,157,112,38,138,87,85,148,218,191,25,
60,50,210,82,185,132,43,91,30,101,57,15,86,58,115,8,45,72,45,21,237,65,66,218,
42,228,179,162,239,76,110,140,78,234,203,255,91,17,18,223,88,91,59,151,42,38,95,121,
222,197,36,28,239,128,252,1,141,209,61,226,153,153,9,216,71,42,246,31,0,29,130,21,
78,211,66,35,31,200,39,188,132,204,116,118,33,61,34,6,124,212,103,202,100,255,139,105,
111,145,142,65,100,27,118,68,97,234,28,39,82,178,193,126,8,18,97,136,8,144,88,92,
138,120,24,46,96,227,206,57,73,5,143,181,20,238,189,114,215,140,37,13,5,1,246,115,
187,22,200,236,163,140,208,128,67,85,8,249,161,29,226,50,117,14,98,4,167,78,244,19,
129,228,90,35,249,108,21,152,69,196,194,196,24,93,92,247,76,34,233,170,21,177,244,45,
160,76,162,150,248,211,34,32,5,132,44,80,200,98,83,247,159,212,18,142,251,15,116,22,
97,68,207,194,234,109,100,19,239,169,119,231,112,164,27,165,19,196,25,51,146,237,182,151,
111,157,131,85,100,116,70,210,225,88,220,252,141,221,26,227,105,11,34,109,143,103,43,160,
211,30,123,51,149,98,153,147,246,91,204,74,20,9,236,190,241,124,131,207,26,72,0,188,
21,204,97,4,139,207,31,216,77,120,107,83,227,185,245,236,252,180,113,101,58,145,66,83,
161,18,54,15,181,210,138,187,197,237,87,26,232,93,101,156,14,198,8,105,108,138,188,173,
116,188,156,38,202,200,74,58,164,157,195,213,82,132,222,16,197,177,43,125,84,189,252,102,
13,217,28,74,192,68,36,122,1,255,254,241,221,153,170,236,240,127,229,116,223,183,134,208,
76,46,219,113,218,226,58,118,244,188,21,119,134,13,52,64,81,117,194,244,76,54,239,1,
190,100,88,162,12,215,185,130,159,91,180,233,243,207,195,92,53,187,188,1,66,171,184,193,
200,129,59,35,235,142,153,107,89,219,10,101,43,247,38,230,223,68,232,195,51,138,165,193,
203,143,96,252,69,236,221,44,89,230,87,120,183,78,206,221,207,200,168,154,128,17,53,122,
198,188,240,5,87,223,120,182,110,25,251,35,230,20,156,112,23,135,158,236,196,201,83,178,
181,6,182,199,252,106,73,43,201,214,173,249,26,51,133,115,206,28,70,89,162,197,196,120,
195,61,157,240,41,132,64,94,238,19,163,80,5,14,113,246,85,181,16,196,232,176,202,222,
227,174,77,22,84,192,35,40,192,108,146,173,105,23,56,183,201,115,24,165,191,120,164,162,
39,118,235,153,111,156,195,18,145,131,81,254,146,99,243,46,95,71,24,147,235,122,174,246,
136,125,183,21,76,120,101,51,185,63,178,64,187,176,60,142,94,243,218,255,55,236,192,235,
232,19,22,81,5,86,139,255,245,172,130,41,38,62,3,247,61,188,116,5,204,191,20,44,
52,89,40,198,106,35,57,2,136,29,2,87,207,173,98,160,15,28,102,10,181,63,13,69,
237,113,150,235,133,58,61,194,47,75,87,209,215,232,152,148,242,53,42,18,237,161,176,107,
109,40,16,59,47,202,244,18,192,27,90,185,137,97,150,98,62,182,25,210,3,137,153,213,
254,193,142,17,254,75,250,129,108,227,39,38,131,148,34,49,222,118,232,40,13,18,77,153,
65,160,154,97,239,13,100,241,148,215,251,60,33,89,96,58,103,95,185,37,126,98,1,193,
1,198,156,215,23,66,34,66,64,149,233,51,10,33,11,55,108,46,143,105,82,219,72,9,
240,66,250,240,65,42,32,33,219,214,23,75,200,90,237,105,172,155,8,228,245,14,226,96,
59,197,80,131,112,211,190,197,89,151,101,122,224,26,7,214,155,200,97,191,107,57,114,102,
32,214,133,157,20,124,45,185,116,96,214,11,136,100,48,55,41,138,236,177,134,4,133,208,
11,202,
};

/* bell50: 3768 bytes */
static const uint8_t lva_bell50[3768] = {
76,86,65,49,2,32,50,0,50,0,24,0,83,0,32,0,8,0,0,1,184,14,0,0,
0,0,0,0,183,77,35,56,0,0,0,0,122,167,228,24,115,171,232,48,107,176,235,72,
105,149,225,100,116,222,250,94,97,151,228,124,94,150,228,151,112,220,250,120,92,136,223,176,
111,224,252,141,94,166,239,180,90,148,229,204,86,143,228,225,110,226,252,167,59,140,228,255,
84,153,233,237,94,135,236,255,56,156,239,255,107,220,252,198,72,154,242,255,59,172,243,255,
61,187,250,255,99,170,252,254,100,215,251,225,82,192,254,255,67,204,254,255,103,227,254,239,
79,217,255,255,99,212,254,255,92,227,255,255,106,233,255,255,151,215,22,130,75,162,112,114,
183,157,217,46,23,199,141,250,197,119,191,246,199,94,78,34,246,190,123,86,213,165,255,5,
252,226,14,116,191,170,185,210,33,219,67,125,81,11,64,174,76,58,220,183,115,114,249,237,
23,219,153,218,60,123,66,142,8,140,113,223,244,12,42,252,236,157,172,210,162,254,146,230,
191,179,65,209,90,231,112,193,251,27,71,13,228,129,89,90,252,91,97,16,245,191,114,114,
17,85,31,3,227,71,228,223,26,213,104,177,163,231,145,176,107,76,221,190,189,123,61,127,
81,154,104,11,234,247,139,66,51,201,146,28,99,248,27,207,0,2,46,202,50,244,123,210,
158,71,241,175,14,94,59,253,202,98,182,127,199,92,35,212,48,141,63,30,63,53,24,53,
55,205,131,106,195,71,72,182,120,243,86,47,253,146,251,44,147,109,159,215,133,134,159,129,
135,110,245,227,161,235,136,120,119,49,4,199,209,154,33,53,143,234,50,227,178,80,216,66,
195,219,188,194,180,9,192,169,78,122,163,66,141,174,35,194,127,4,176,248,20,148,85,136,
168,159,160,161,177,85,218,25,58,229,223,123,240,189,75,5,240,124,173,147,175,213,130,168,
15,185,91,213,160,206,97,172,110,191,97,21,26,108,249,197,134,5,121,210,157,186,205,44,
249,28,156,209,54,172,36,4,234,35,72,13,67,219,119,181,188,48,53,101,227,84,1,19,
228,48,28,252,23,186,240,98,121,19,72,28,194,217,74,121,219,6,69,149,5,180,138,136,
209,37,13,53,20,77,197,3,192,200,158,124,99,43,173,135,146,17,79,148,114,9,166,75,
91,97,77,80,96,106,45,170,203,174,142,239,20,150,116,10,208,173,79,146,172,246,150,108,
139,222,123,94,33,207,185,57,154,201,230,8,87,103,82,224,206,18,234,196,104,114,204,95,
248,134,233,239,170,151,144,84,119,199,139,243,3,40,233,145,6,32,122,79,55,249,144,124,
24,195,134,78,107,135,181,65,125,18,122,61,165,140,61,96,129,2,120,147,25,89,14,181,
192,243,157,91,77,115,125,223,156,163,167,227,228,212,43,6,124,253,196,43,199,251,34,126,
185,42,166,88,250,231,100,80,78,222,217,177,158,104,210,252,212,145,21,174,213,5,25,92,
159,218,185,73,165,196,95,27,7,192,110,134,50,120,54,11,60,70,169,95,42,80,29,108,
10,235,132,79,111,252,255,230,35,13,14,105,178,207,1,78,12,22,95,23,234,254,31,25,
213,126,123,113,225,70,50,55,68,229,59,122,30,84,86,179,229,19,5,221,8,251,245,138,
167,41,16,73,72,93,114,35,133,226,175,217,69,162,9,195,125,216,61,98,183,63,103,64,
1,122,4,83,239,52,227,151,139,144,96,8,238,149,246,216,163,131,226,90,57,49,36,119,
91,45,72,140,18,56,47,195,10,48,87,163,224,5,61,109,46,232,15,158,142,156,66,31,
61,28,43,156,21,142,204,71,94,149,87,170,91,174,189,95,121,27,175,162,83,195,144,44,
150,80,81,242,40,205,146,138,153,230,117,85,242,85,193,154,181,225,243,178,47,28,77,181,
205,92,237,83,178,54,223,63,249,40,135,4,196,76,225,139,53,239,86,190,208,44,85,230,
91,137,115,12,203,7,145,40,57,109,8,126,116,205,20,201,133,250,67,76,226,52,214,147,
88,65,88,9,49,122,32,48,246,199,68,10,141,128,146,25,62,88,197,112,148,66,65,29,
242,103,156,145,59,126,41,97,49,130,178,208,226,254,20,13,233,46,24,221,83,53,247,70,
109,236,113,221,74,222,196,231,233,221,3,18,91,73,153,130,184,131,169,82,204,162,47,94,
38,233,143,78,163,17,180,69,204,231,47,3,10,28,28,250,164,209,140,166,206,70,163,34,
67,194,155,228,41,28,110,155,90,45,111,208,186,21,223,169,53,110,87,243,61,241,164,155,
77,158,79,116,152,54,129,247,227,155,57,89,6,239,50,166,151,218,162,30,8,131,130,251,
74,192,110,114,61,88,233,5,155,108,169,229,107,135,75,193,26,23,27,138,33,108,71,125,
6,26,177,109,27,255,192,150,234,127,4,217,201,228,146,130,48,24,234,51,29,64,204,126,
92,0,44,19,177,92,87,172,85,249,128,58,27,204,28,190,180,132,253,255,81,243,142,118,
65,247,155,176,25,241,50,144,102,253,240,4,106,60,111,70,213,23,118,8,8,218,197,244,
13,133,70,127,198,71,201,96,60,156,127,90,70,120,139,16,196,55,126,2,70,234,28,67,
165,79,23,211,59,230,60,217,241,68,119,39,66,5,56,184,64,243,120,153,19,49,105,253,
89,49,145,98,203,29,146,209,157,102,214,245,113,67,235,154,16,24,190,22,250,143,82,53,
59,181,173,85,187,199,72,194,98,193,183,178,63,114,201,163,215,180,195,8,32,111,51,238,
112,40,95,53,17,154,63,145,14,218,17,251,30,65,1,47,26,23,235,4,14,29,102,193,
92,15,238,216,3,84,179,14,59,0,115,109,151,110,226,74,191,177,91,250,34,109,141,154,
204,40,177,243,125,112,134,39,214,42,69,250,4,197,47,114,107,53,160,157,213,192,215,8,
28,208,56,10,154,243,179,146,90,237,6,15,202,51,114,236,177,141,141,115,2,56,102,210,
49,26,124,229,219,15,245,231,91,190,189,226,51,213,152,158,141,255,103,237,143,17,205,20,
0,29,129,71,82,177,97,141,248,85,13,204,233,99,108,79,34,205,133,141,50,141,142,119,
141,15,251,106,3,204,135,83,217,190,211,104,244,220,228,98,167,252,179,50,61,218,75,17,
240,135,104,235,119,83,74,194,188,86,239,184,200,200,27,161,253,50,22,206,124,249,7,118,
127,134,216,252,47,171,10,212,31,225,241,227,72,205,228,21,135,57,13,47,9,88,98,147,
79,210,207,127,78,178,129,125,192,182,217,19,67,159,103,47,154,171,78,34,40,227,7,92,
54,183,205,171,203,82,98,135,68,147,109,140,18,79,219,227,173,104,215,91,221,242,109,183,
101,43,85,221,98,134,174,117,201,102,138,240,223,145,77,20,192,204,187,11,77,176,2,83,
101,238,80,194,141,234,2,68,113,161,3,202,122,183,94,19,149,211,36,205,149,135,180,245,
17,141,58,248,132,253,146,23,39,138,141,34,37,132,94,151,240,122,10,55,134,100,219,166,
86,105,241,152,118,174,145,77,102,50,250,99,112,53,166,45,129,246,231,165,145,46,254,2,
237,139,55,96,127,40,45,24,57,219,103,235,169,243,109,110,106,116,128,251,29,91,236,56,
16,112,224,20,169,56,30,29,204,69,120,205,197,123,222,198,12,27,99,17,166,49,70,178,
104,77,249,35,74,122,134,162,163,17,251,242,104,40,217,100,43,174,53,217,161,236,199,151,
145,75,84,110,195,18,67,51,10,185,96,37,69,2,168,152,55,151,206,79,147,112,48,118,
163,148,124,183,70,2,140,85,230,3,130,34,140,221,86,250,249,205,85,107,123,146,126,122,
133,30,160,233,207,16,238,239,199,162,142,148,65,219,155,212,84,111,72,103,108,127,64,69,
228,193,199,189,246,224,0,238,177,195,177,212,91,240,202,19,97,167,214,232,224,64,62,110,
13,236,219,211,193,177,136,148,56,104,9,79,172,51,63,101,238,229,187,42,110,249,155,111,
168,112,133,75,151,105,170,16,212,203,49,208,147,175,255,187,1,57,140,151,192,233,60,143,
38,140,84,220,173,180,247,54,232,68,229,122,5,139,44,158,18,223,34,85,193,212,4,213,
88,24,250,45,155,174,222,30,22,36,160,62,101,52,147,240,67,10,244,143,24,189,209,111,
103,248,69,83,36,123,11,37,210,94,25,25,145,250,157,49,22,48,246,200,190,80,93,253,
156,231,187,67,68,213,199,187,228,156,152,62,5,106,200,79,80,113,10,6,77,3,89,79,
221,162,111,143,192,153,229,114,130,61,47,53,203,226,154,147,125,46,222,35,237,96,156,173,
52,215,169,9,13,221,193,34,106,46,45,50,160,40,194,138,221,102,185,120,190,175,37,68,
255,166,24,199,46,216,181,203,152,59,216,148,24,101,165,189,248,12,58,164,80,244,159,30,
155,45,127,142,178,89,146,202,99,168,54,233,25,30,253,173,171,95,128,122,161,87,7,175,
46,21,115,94,137,198,50,145,189,45,252,221,129,164,130,8,55,6,161,42,128,136,165,114,
110,39,63,116,217,157,55,177,67,11,218,132,121,30,3,111,41,171,207,192,57,230,142,121,
232,167,164,19,180,82,242,112,172,231,238,138,54,122,187,170,74,240,251,53,58,127,93,204,
3,79,129,176,61,4,63,146,87,188,97,155,0,110,77,102,227,43,87,213,114,170,174,193,
177,121,73,169,49,68,206,71,200,82,42,41,202,50,65,76,241,183,57,67,2,180,79,84,
18,17,97,80,254,249,147,102,95,137,5,183,14,222,61,255,213,64,128,12,199,198,166,161,
64,160,29,108,122,142,165,92,61,41,212,161,207,106,31,18,231,22,157,226,236,39,156,91,
77,187,238,141,94,210,25,122,52,82,52,253,28,11,168,64,169,133,12,32,230,119,190,183,
148,147,10,98,42,77,13,94,52,110,159,65,37,176,90,170,211,206,43,77,52,52,44,135,
161,195,225,101,12,203,158,20,105,45,159,145,36,65,0,249,59,181,67,243,208,140,25,117,
3,111,153,5,116,111,121,231,89,204,175,110,0,98,71,166,176,93,6,189,17,145,110,250,
21,33,85,239,99,74,95,217,25,58,29,29,199,30,183,84,188,178,211,76,42,163,25,189,
214,204,166,41,136,144,197,80,199,183,222,173,249,199,230,22,216,119,118,35,235,202,156,35,
193,229,249,74,107,28,188,20,48,113,55,247,119,119,217,176,202,178,138,125,76,177,246,33,
6,194,98,107,15,191,172,84,229,41,124,254,155,128,162,241,53,5,252,71,137,142,106,115,
70,91,74,227,244,13,157,90,167,59,194,186,76,104,116,37,84,26,183,92,33,226,106,77,
26,207,6,134,122,129,165,180,196,131,11,151,77,115,50,169,142,28,193,198,171,114,1,213,
39,218,85,154,161,79,17,149,158,201,239,204,89,221,57,76,214,73,149,134,32,225,115,29,
139,108,193,44,170,119,86,6,90,203,167,121,153,44,158,234,232,182,83,93,68,64,50,18,
95,50,130,253,85,107,68,145,203,1,215,128,156,209,242,249,26,182,154,0,13,80,98,124,
77,21,187,45,51,155,116,17,237,211,136,119,95,185,139,194,6,36,34,31,107,79,84,157,
61,15,50,62,160,14,174,237,94,199,221,17,59,184,96,205,133,222,15,8,191,221,12,186,
96,217,77,87,14,58,153,65,165,97,0,46,85,102,60,5,213,80,132,190,227,79,149,181,
20,212,68,136,27,95,178,109,182,163,167,60,120,139,64,4,3,0,9,150,169,199,109,34,
224,149,157,63,111,182,160,207,159,129,195,68,170,115,20,159,235,145,81,197,216,185,86,38,
168,41,200,243,214,6,73,3,154,170,25,21,29,194,208,79,39,193,85,133,15,235,36,207,
108,185,12,86,37,72,62,55,191,59,116,199,182,76,42,223,87,32,5,124,161,27,26,217,
4,190,114,143,165,197,86,254,69,96,246,52,13,250,234,51,160,225,248,193,214,184,246,12,
143,183,45,123,53,5,91,142,101,223,149,194,163,249,17,51,100,61,237,8,211,255,47,110,
90,212,25,113,237,255,211,250,4,217,202,5,236,54,45,255,189,191,31,211,133,181,143,222,
175,39,218,15,79,16,176,169,93,13,160,34,242,235,154,48,56,187,198,206,5,54,159,195,
58,141,57,124,163,109,84,182,19,225,113,0,84,75,255,55,190,150,176,240,134,241,88,157,
37,16,251,144,207,90,87,71,79,70,228,252,214,247,237,65,188,246,5,19,248,12,215,5,
212,131,81,170,121,162,180,99,79,3,209,194,156,225,102,72,94,93,189,196,5,165,195,125,
79,224,229,138,87,101,84,151,228,214,194,116,251,49,144,213,214,150,239,149,150,155,12,57,
232,105,17,2,115,10,207,115,10,126,245,29,162,72,192,41,225,71,120,7,99,129,170,182,
156,253,88,46,112,93,172,116,70,21,130,233,168,105,145,80,142,57,73,201,83,86,116,71,
83,236,209,51,133,237,115,185,139,45,14,135,39,159,48,176,214,178,167,207,249,244,80,30,
217,253,16,64,50,116,173,175,110,134,124,7,157,181,43,125,197,145,248,54,33,178,186,125,
215,248,47,82,249,195,39,136,197,198,210,52,134,104,171,8,110,63,82,192,252,114,225,71,
203,132,77,4,206,15,230,159,171,163,185,182,100,130,166,27,15,44,41,196,65,156,200,220,
51,135,76,243,248,101,65,177,58,150,120,121,185,93,165,228,194,183,187,70,111,239,65,61,
77,252,77,167,110,171,186,148,69,215,10,229,219,14,28,151,76,151,82,53,112,98,144,241,
238,184,110,119,77,45,25,69,167,66,189,58,161,201,99,92,40,111,87,184,46,218,245,143,
167,108,51,74,161,0,49,164,88,196,149,119,220,75,104,195,249,222,203,142,54,67,197,67,
201,117,44,6,59,82,227,97,66,15,137,207,175,63,215,126,83,171,115,24,236,10,99,181,
238,223,75,74,36,177,89,248,7,85,220,119,230,181,229,136,85,80,215,46,165,14,132,87,
137,81,142,62,169,202,102,63,238,14,171,129,213,220,106,214,227,63,220,205,160,35,98,66,
47,34,136,210,41,121,115,159,147,204,101,139,248,181,202,20,125,115,37,42,182,191,57,175,
62,238,215,100,227,216,74,74,179,60,54,56,105,147,197,12,88,221,202,89,38,147,28,15,
72,51,183,77,145,197,33,100,6,189,32,115,68,115,98,71,88,88,32,164,187,252,175,0,
208,126,86,97,182,66,161,0,149,50,107,108,151,208,208,208,37,166,199,139,233,255,46,59,
89,229,14,170,111,82,40,231,126,6,176,231,145,98,157,101,210,36,158,72,72,63,100,92,
9,225,212,59,143,175,52,231,97,238,219,49,107,111,167,158,36,37,59,133,99,128,151,136,
203,126,245,81,192,51,150,51,87,86,96,132,47,59,55,30,122,200,57,230,90,198,148,23,
108,74,4,193,203,177,209,131,93,196,70,202,27,24,67,33,97,33,21,4,249,155,52,153,
178,141,111,198,210,170,165,172,106,196,103,181,178,32,129,196,161,132,252,118,242,138,255,169,
71,203,90,42,65,252,5,247,97,85,137,213,121,235,212,94,245,22,112,232,85,63,99,46,
249,8,40,92,57,63,250,102,108,75,71,180,63,132,210,194,228,195,143,132,94,138,139,192,
28,130,14,159,44,86,180,94,104,64,189,156,170,79,229,228,241,133,235,213,22,53,136,107,
5,248,115,72,67,206,62,142,230,97,113,217,86,197,22,32,14,244,91,182,206,122,233,197,
14,202,24,193,192,239,97,26,75,21,108,156,105,110,182,121,61,87,237,217,243,47,48,164,
45,198,204,65,34,177,173,85,181,170,94,35,254,175,235,61,4,3,102,210,118,15,80,45,
106,85,164,129,193,235,227,21,200,209,21,44,75,206,176,148,50,209,210,122,67,204,98,202,
200,233,201,8,232,182,24,36,183,63,246,104,120,61,33,184,86,170,193,15,161,251,105,13,
29,112,41,97,248,112,40,224,54,81,149,15,78,17,39,46,109,151,224,230,199,241,48,85,
167,235,91,164,132,46,248,0,197,163,70,218,3,128,196,138,229,105,253,141,94,169,39,127,
114,102,52,150,215,138,137,134,136,232,76,123,110,229,63,96,132,200,196,146,32,29,244,210,
82,189,185,67,51,33,87,97,90,208,239,70,36,137,171,125,161,193,242,252,138,150,162,9,
200,115,158,219,132,120,149,143,117,127,39,194,41,245,102,148,114,47,75,13,184,123,124,128,
200,83,251,249,4,7,215,84,206,226,158,219,52,150,22,162,0,162,95,87,24,93,162,68,
27,31,103,117,110,187,220,137,74,135,5,77,148,121,16,216,152,193,251,15,77,33,214,134,
217,148,100,38,123,121,164,36,177,73,121,187,56,91,110,150,51,128,42,242,1,23,225,48,
};

/* plant50: 5180 bytes */
static const uint8_t lva_plant50[5180] = {
76,86,65,49,2,32,50,0,50,0,24,0,83,0,32,0,16,0,0,1,60,20,0,0,
0,0,0,0,31,31,65,74,0,0,0,0,122,162,155,20,112,166,157,45,97,194,160,66,
118,112,143,90,116,111,145,125,94,208,166,90,86,194,155,122,113,110,143,163,98,95,127,217,
76,81,126,255,85,214,167,144,126,124,164,188,90,95,126,253,84,90,145,255,70,189,146,187,
121,116,161,223,100,105,160,255,90,237,184,170,69,194,150,216,117,120,173,254,70,181,146,244,
91,238,185,192,131,136,186,255,53,199,146,254,76,205,162,255,88,238,187,221,56,222,164,255,
79,227,175,255,66,242,180,255,91,246,190,255,109,255,205,255,210,27,174,50,195,147,251,87,
240,34,173,84,172,141,147,95,99,217,17,144,97,84,92,214,109,143,183,61,186,180,252,213,
251,82,12,167,69,251,89,206,123,212,105,154,186,113,148,246,192,194,220,7,191,107,30,166,
240,166,104,99,70,211,219,16,145,125,93,6,60,106,121,36,178,0,64,255,94,242,45,62,
186,220,173,147,200,226,222,0,147,103,219,207,247,66,137,30,172,12,81,203,128,1,108,189,
57,177,18,214,91,51,235,33,127,37,1,206,229,202,181,172,238,61,20,58,48,178,97,65,
87,197,119,183,75,36,172,181,71,1,234,45,51,6,205,254,22,175,107,234,114,67,252,22,
231,197,162,1,157,210,167,72,16,163,69,137,36,71,175,98,41,140,179,33,177,246,26,243,
51,68,195,10,30,33,70,26,37,51,214,41,106,108,177,248,249,119,243,20,98,237,87,197,
146,81,214,145,105,26,9,83,208,141,192,22,229,15,40,12,126,245,29,29,147,89,157,219,
33,136,122,47,192,29,197,176,39,171,9,189,180,151,229,252,184,181,120,153,159,234,232,31,
172,122,75,230,197,108,233,175,129,9,14,150,188,233,87,30,63,46,63,218,22,189,235,192,
16,227,180,107,21,83,61,106,163,125,249,122,177,219,70,104,214,38,128,4,201,60,97,118,
32,75,87,43,77,72,66,109,163,82,3,1,91,227,140,5,159,53,27,201,6,151,125,33,
205,149,103,103,206,205,9,73,38,39,197,168,30,241,113,243,130,126,190,169,183,113,35,66,
189,19,227,123,137,29,127,161,211,76,201,208,192,128,84,185,156,28,160,154,30,163,66,162,
21,5,179,82,5,69,100,10,255,51,24,107,155,222,88,43,183,231,47,87,149,251,40,190,
182,233,128,251,25,51,225,159,188,111,51,245,213,104,118,62,50,208,97,85,248,242,195,75,
183,195,156,5,19,180,139,254,146,208,64,250,134,60,191,11,31,178,36,140,97,72,241,35,
228,109,126,43,6,68,165,90,19,90,38,109,195,213,124,152,193,229,115,188,228,159,141,58,
185,214,177,171,21,136,18,193,111,81,91,243,143,93,232,91,188,20,67,165,118,142,53,79,
133,209,220,99,170,6,222,93,64,65,32,53,169,32,243,88,111,243,47,87,59,109,186,224,
86,197,54,165,172,219,163,15,80,98,167,175,216,170,90,188,123,207,188,93,210,202,63,147,
176,167,231,133,183,177,134,177,236,127,243,151,193,166,142,14,114,40,126,8,227,181,50,151,
16,44,105,238,191,230,49,17,76,94,109,4,169,113,26,190,214,174,183,200,127,227,168,45,
1,100,5,25,46,238,166,122,157,29,13,241,8,1,108,202,190,56,162,50,135,55,1,75,
220,136,102,201,217,60,87,29,65,16,75,21,179,47,28,221,94,103,132,191,116,112,60,128,
197,218,85,108,101,170,236,110,32,195,36,186,117,109,166,218,2,159,203,85,235,143,26,20,
237,146,202,176,183,139,243,99,189,126,175,107,13,74,246,67,32,79,30,112,197,14,204,140,
20,48,46,17,15,248,144,55,127,231,137,152,130,169,20,153,206,130,82,46,56,167,39,129,
210,246,44,40,31,62,145,150,84,143,201,197,71,9,185,233,144,2,77,92,78,155,207,84,
250,149,20,93,51,206,175,163,11,114,200,73,8,14,39,149,173,249,220,29,46,131,142,227,
18,177,253,214,106,24,136,246,222,97,189,247,231,14,177,238,219,107,198,128,77,140,228,121,
203,229,220,103,180,110,149,175,255,229,153,239,150,2,247,161,162,12,244,164,2,184,141,181,
189,197,122,107,198,141,157,254,86,254,131,102,213,118,198,108,192,238,9,99,182,132,172,117,
138,159,128,189,232,244,101,18,71,77,227,38,233,223,60,225,203,47,228,145,225,205,95,60,
229,46,243,216,119,211,157,55,41,106,244,7,221,199,251,163,205,85,37,115,101,248,225,159,
83,1,53,122,121,55,233,16,173,187,125,238,64,202,157,238,89,61,201,5,244,54,54,64,
113,150,163,13,82,232,56,166,220,222,104,118,243,20,234,113,34,123,150,167,250,168,171,16,
57,206,162,96,210,184,239,108,42,33,79,109,186,222,97,75,151,187,253,210,124,210,104,135,
23,114,53,21,164,138,155,12,129,119,27,34,117,151,128,153,24,51,163,249,21,66,58,15,
149,97,231,4,130,242,32,187,108,68,35,255,32,2,214,49,240,145,9,139,36,94,3,185,
246,205,201,219,205,45,7,211,120,217,173,13,106,239,251,10,178,143,58,24,77,16,117,114,
19,124,74,146,196,241,2,125,224,141,228,65,87,203,146,75,34,80,134,100,119,42,29,219,
99,48,47,169,255,115,238,44,40,36,227,116,73,111,13,135,0,80,105,85,1,255,144,58,
148,117,21,93,154,225,200,106,17,34,54,59,115,10,126,156,145,11,166,75,49,74,165,75,
190,1,40,64,140,249,87,27,199,252,193,118,79,108,115,51,186,82,101,33,78,179,143,16,
25,138,49,99,174,206,147,31,163,189,90,34,175,101,83,185,78,82,154,112,45,11,23,152,
212,246,239,174,73,106,6,4,192,122,211,51,208,234,123,79,80,48,68,60,233,186,155,141,
205,191,158,129,204,183,15,48,221,46,119,140,217,51,159,81,15,29,45,94,28,133,104,236,
1,32,202,237,174,30,118,71,105,212,243,106,99,133,209,189,136,2,94,129,97,246,145,123,
127,82,47,138,72,10,62,47,212,41,215,80,246,54,156,246,245,175,190,118,52,31,100,42,
215,80,87,184,165,12,219,71,255,127,254,64,104,164,246,204,215,246,183,68,210,148,109,54,
217,162,66,181,151,179,54,170,206,238,242,177,159,232,163,93,65,80,132,50,204,67,197,190,
183,101,231,181,200,32,11,144,204,28,130,217,150,228,153,6,162,30,167,184,59,55,220,229,
76,41,53,10,227,52,235,95,152,93,155,158,41,4,11,95,214,45,92,118,192,198,182,168,
150,58,16,39,242,236,90,238,206,153,156,3,16,255,156,173,170,107,68,107,73,225,30,134,
239,105,152,183,52,185,248,192,252,164,192,128,106,213,186,59,196,138,140,204,89,102,117,196,
223,215,90,112,225,237,244,56,38,253,27,48,30,144,150,216,198,189,237,67,97,143,221,152,
238,90,177,125,238,4,110,253,178,56,155,48,197,86,22,224,175,248,221,218,105,19,5,233,
246,102,117,91,137,229,59,171,43,141,44,148,255,235,178,53,49,30,209,155,34,88,95,218,
41,0,218,246,213,82,21,234,208,181,216,106,162,27,244,158,236,101,126,249,16,79,83,150,
8,152,247,112,16,113,184,92,10,78,125,244,252,152,254,192,227,37,137,145,184,95,132,108,
167,210,68,73,74,14,83,69,166,229,146,60,48,26,113,56,198,163,94,136,135,250,73,87,
77,115,54,249,81,70,185,1,143,102,63,53,178,89,11,86,134,42,129,208,108,69,110,12,
102,103,196,28,145,132,67,16,70,230,178,225,182,188,13,144,51,233,13,221,91,123,23,118,
59,52,17,174,38,144,80,66,100,98,148,123,196,252,55,243,27,7,249,86,236,37,151,33,
83,26,173,52,81,221,15,251,15,174,66,192,99,65,15,39,80,84,4,136,138,98,188,67,
125,247,60,218,132,22,97,154,135,83,107,183,145,131,102,247,200,208,77,34,43,128,86,245,
13,86,197,116,150,27,32,99,176,101,78,104,167,233,34,104,184,140,195,164,22,157,30,158,
218,60,107,30,198,88,173,251,242,212,127,199,44,255,27,185,33,145,181,126,81,149,43,248,
154,176,33,177,127,126,8,102,249,13,172,82,147,110,187,62,156,187,94,45,233,135,111,132,
195,192,35,78,21,123,157,20,148,55,136,44,217,192,204,232,75,194,22,99,189,194,120,27,
223,148,199,231,25,73,243,254,200,37,25,67,74,62,255,234,190,182,37,106,227,134,105,51,
227,92,100,180,123,23,25,212,158,221,80,82,111,197,196,237,200,143,113,226,7,26,166,11,
144,234,40,94,224,140,196,245,244,178,26,177,175,181,175,17,235,44,125,143,197,237,78,204,
78,77,125,29,254,108,82,44,106,30,65,18,115,167,30,18,152,0,42,49,91,21,183,168,
39,65,219,174,117,139,227,197,30,92,201,237,70,219,111,233,20,113,66,191,213,172,10,167,
8,137,221,114,201,178,80,160,39,151,191,152,186,255,46,154,154,178,231,138,50,227,137,73,
234,118,240,159,171,26,22,123,40,12,48,73,37,249,155,197,168,138,102,121,95,102,152,45,
66,210,183,175,220,188,9,47,248,62,206,116,169,212,174,230,81,145,38,159,78,255,142,141,
60,92,29,248,70,58,90,22,76,176,52,216,23,89,167,7,242,94,195,28,62,122,76,75,
14,174,107,76,180,134,34,39,191,65,92,54,136,18,219,89,40,168,209,230,18,249,167,195,
171,7,77,138,50,71,167,204,34,67,0,46,21,48,247,213,69,251,159,252,96,168,103,120,
97,77,25,178,93,211,245,223,180,113,125,149,223,6,54,106,107,149,79,144,43,215,239,227,
15,149,35,47,130,230,121,138,129,204,241,124,94,25,239,221,228,132,111,59,237,235,97,251,
107,184,112,63,230,111,193,170,4,202,18,16,161,227,60,84,84,201,131,192,97,37,244,60,
103,254,141,227,230,255,87,72,240,54,194,29,247,190,26,1,72,79,23,161,246,20,99,224,
76,237,92,87,242,120,20,224,180,188,159,117,101,132,137,152,173,104,90,68,10,51,55,252,
225,48,78,136,152,20,156,102,61,149,90,235,163,196,10,27,199,124,119,168,81,252,30,227,
78,169,250,88,175,81,229,204,11,238,148,40,232,80,10,168,251,66,93,117,72,50,46,173,
11,92,124,126,212,39,185,25,61,83,17,65,204,57,255,211,159,117,77,144,64,130,1,105,
13,147,255,26,141,33,96,96,45,53,21,251,230,226,108,241,99,133,114,110,91,69,45,126,
30,91,146,164,182,7,39,184,234,89,228,254,45,175,241,65,150,195,123,106,111,102,113,79,
93,22,76,63,191,57,64,23,140,117,158,32,38,61,111,155,254,42,96,128,165,32,211,205,
126,208,200,135,225,116,195,147,140,196,120,90,232,95,154,15,167,155,156,59,233,63,105,99,
143,175,174,223,15,149,197,143,86,97,85,44,163,13,166,255,221,194,6,241,173,100,76,255,
72,20,41,108,129,138,102,230,226,110,101,105,146,32,173,158,55,112,196,29,195,137,25,227,
106,137,113,105,234,109,239,53,49,12,170,75,125,188,137,237,66,176,106,125,167,22,8,34,
77,181,22,61,252,183,146,145,213,7,236,228,39,64,149,48,152,75,140,201,185,190,240,157,
50,101,145,184,102,49,52,93,19,94,151,46,78,137,142,240,10,39,172,176,78,233,133,160,
117,214,92,46,253,173,130,108,24,2,182,183,227,75,135,1,72,209,88,163,231,181,112,58,
138,221,185,66,236,8,205,34,131,179,240,153,125,74,180,55,202,228,0,13,83,162,43,161,
82,218,198,162,239,130,215,90,98,32,65,209,196,93,51,44,22,90,121,213,216,1,193,146,
184,169,255,10,228,241,186,246,122,106,237,133,29,88,148,252,53,71,173,24,67,155,199,196,
151,13,32,146,34,222,139,97,131,44,96,165,141,1,216,171,63,108,174,212,32,155,90,17,
223,216,21,194,143,106,151,177,42,231,101,252,25,25,71,254,35,222,80,35,138,126,155,248,
56,152,126,161,125,116,10,250,49,101,193,216,120,14,110,38,143,185,88,28,154,37,218,172,
49,181,40,186,233,145,178,45,72,107,153,235,108,8,23,97,114,220,62,174,67,59,204,5,
47,28,15,131,72,184,215,88,254,39,116,191,245,180,170,139,214,187,79,190,106,88,52,113,
71,238,225,37,235,200,237,176,201,80,49,104,199,156,157,94,158,171,230,54,37,182,145,250,
52,64,166,143,213,31,144,49,137,195,157,20,197,141,78,209,212,59,151,160,170,103,221,242,
135,165,57,6,130,5,80,228,166,31,220,160,214,112,126,113,188,59,255,160,238,227,121,224,
58,169,236,107,67,251,179,93,191,247,238,92,107,80,42,187,97,24,115,18,187,155,151,69,
80,169,224,59,75,39,56,210,211,24,9,93,187,171,162,10,26,169,224,133,151,5,48,194,
2,237,247,130,216,68,215,205,214,225,26,72,233,174,249,239,162,146,224,168,91,255,47,115,
149,107,85,191,106,168,146,33,167,229,131,204,2,224,85,206,155,229,53,67,62,161,2,179,
103,76,222,10,75,137,158,175,56,214,114,143,18,166,167,213,47,91,190,227,172,106,1,31,
22,201,9,26,39,39,11,235,193,209,102,138,133,90,44,244,67,150,120,200,188,199,159,6,
147,58,22,134,194,96,248,30,208,172,7,74,134,126,172,144,123,78,33,214,66,188,205,31,
239,137,8,100,187,84,72,126,88,221,167,70,140,103,59,89,135,152,90,42,71,63,214,232,
132,95,26,0,43,111,31,169,20,20,51,73,39,120,129,62,198,242,72,63,59,126,124,117,
155,244,220,28,20,163,215,176,215,75,123,90,230,4,132,110,142,24,247,229,236,101,151,12,
95,139,214,204,68,202,48,207,12,24,79,240,19,24,84,216,89,132,88,248,82,77,178,6,
245,11,38,14,46,31,114,212,125,63,27,106,193,239,71,255,148,154,243,232,166,74,16,106,
223,163,173,164,134,43,63,165,67,67,224,4,76,216,242,17,80,123,2,13,60,231,46,66,
72,172,35,219,75,206,131,52,204,5,135,152,228,30,72,178,18,219,44,163,121,67,146,39,
247,151,30,145,94,144,67,1,21,84,187,8,21,148,43,180,39,227,127,142,187,255,214,48,
49,93,242,130,186,100,223,178,142,195,32,133,17,30,61,235,36,184,247,177,13,65,190,170,
31,58,10,212,240,216,82,201,77,217,1,32,227,245,172,82,69,91,176,144,186,223,11,206,
139,28,255,10,36,174,66,183,45,109,207,75,116,75,237,101,79,86,160,200,100,221,45,200,
152,77,233,200,114,248,36,70,8,232,192,38,31,112,86,104,16,70,156,85,152,9,243,173,
184,19,120,186,251,126,130,63,33,40,118,192,191,68,94,122,182,156,228,76,63,191,169,254,
111,150,173,238,83,124,92,255,65,159,225,229,145,165,153,144,105,238,174,74,18,244,176,82,
37,158,224,217,44,225,153,253,207,91,109,71,20,229,17,162,113,240,5,207,10,25,155,138,
211,34,165,140,77,245,229,154,169,208,249,245,236,6,112,208,157,72,162,16,11,210,190,189,
181,132,176,109,219,195,251,57,114,89,235,234,201,153,15,57,81,216,97,41,222,246,109,147,
138,26,247,245,42,135,110,119,147,31,76,44,241,60,14,206,133,147,32,104,89,166,101,197,
116,160,142,248,79,91,8,85,87,96,58,52,191,86,24,231,198,139,22,92,62,22,82,0,
34,227,37,165,118,223,129,20,18,155,161,219,164,183,161,118,166,166,151,247,3,148,120,33,
69,57,182,185,230,41,70,122,240,186,221,18,245,92,39,125,197,120,38,101,101,178,61,91,
226,254,244,185,233,189,4,200,218,183,252,35,143,152,92,193,139,168,120,48,93,15,249,64,
162,118,252,181,140,97,204,5,102,100,54,22,193,40,172,95,68,78,228,188,52,204,18,58,
192,36,235,159,132,94,26,25,254,151,24,23,97,4,82,54,99,168,37,87,224,217,161,78,
133,205,6,11,51,171,206,100,151,28,185,95,165,248,139,102,218,41,135,46,194,7,88,102,
2,229,41,81,154,237,180,49,140,225,116,186,29,20,142,128,166,94,27,115,165,151,251,57,
9,67,248,224,169,28,246,16,198,5,144,154,85,223,122,191,64,11,115,94,217,141,109,181,
208,53,44,23,151,251,206,153,51,219,73,195,215,208,1,129,125,114,34,214,253,68,65,114,
29,188,64,139,36,155,99,184,205,210,179,109,120,219,44,24,140,128,103,223,161,9,145,87,
22,45,150,155,0,176,52,103,153,169,70,107,190,167,236,198,104,202,106,28,64,6,31,172,
196,209,216,105,80,246,171,147,32,149,253,201,236,64,29,190,149,97,61,239,198,76,141,162,
115,202,226,83,208,131,58,52,120,168,86,184,191,19,136,13,195,249,140,50,126,206,134,176,
203,120,190,19,83,54,5,228,50,127,105,22,13,14,205,207,78,154,251,32,114,194,177,104,
14,222,41,13,158,154,236,41,2,150,222,147,16,40,164,163,200,22,180,249,44,41,185,8,
84,251,151,107,89,92,183,72,160,142,5,208,72,45,237,12,236,189,34,27,192,182,95,160,
221,38,79,215,196,34,204,122,93,240,209,158,249,204,251,10,255,53,239,39,21,204,119,37,
41,112,98,173,40,52,59,215,190,153,115,229,59,40,2,172,145,61,252,200,172,14,6,227,
89,20,86,139,143,207,4,140,68,142,57,231,240,118,85,4,225,217,33,89,174,3,205,34,
225,112,128,108,105,219,166,23,54,174,88,53,61,183,233,112,116,50,178,105,3,5,159,172,
187,173,195,233,56,225,151,184,25,149,3,42,217,238,124,178,168,146,242,179,36,4,205,20,
105,135,189,55,209,170,15,53,180,168,151,194,213,153,137,77,3,209,247,173,175,13,189,47,
2,126,227,113,200,101,142,255,209,239,161,228,215,97,221,189,198,182,4,153,25,250,213,96,
174,177,112,116,32,145,145,179,94,67,167,51,135,71,8,209,106,140,3,235,11,21,185,53,
204,116,220,154,12,102,128,111,72,185,47,113,167,13,54,238,205,84,129,52,174,48,151,2,
229,238,89,248,101,238,193,177,237,187,232,196,79,205,101,105,88,194,185,144,100,133,149,227,
73,127,145,3,176,161,77,112,123,219,79,39,179,172,62,9,233,4,223,168,115,202,12,78,
34,142,94,252,101,173,151,89,76,193,212,36,54,149,238,11,188,139,9,51,139,240,239,81,
102,195,244,175,38,58,161,167,1,171,79,157,187,107,136,34,152,73,147,141,63,156,54,13,
91,234,24,166,120,168,58,220,228,103,228,125,54,87,49,95,20,246,174,96,152,142,224,206,
163,107,64,220,158,53,231,205,148,58,35,140,250,58,148,35,214,6,103,15,98,127,240,103,
104,38,58,147,219,254,77,144,54,70,234,8,228,165,246,160,254,215,192,121,93,69,253,66,
175,205,135,41,107,250,1,108,194,108,87,18,6,224,198,229,6,84,84,32,57,111,204,14,
61,241,178,192,4,35,19,24,17,40,228,15,241,11,203,234,166,242,113,173,201,129,86,11,
241,145,12,181,254,187,8,26,248,15,42,197,110,179,3,54,253,81,246,54,27,228,144,229,
17,34,148,244,226,100,127,45,180,4,195,252,153,160,7,126,89,102,236,73,55,222,64,162,
134,38,20,179,118,34,87,23,124,191,34,120,145,105,124,16,104,104,250,177,89,231,232,147,
72,58,99,250,91,225,15,105,99,145,197,45,111,230,202,204,165,115,2,40,26,169,233,178,
10,63,181,52,47,194,203,79,40,77,98,35,39,235,50,56,157,190,252,31,28,180,227,203,
153,193,88,4,164,254,175,41,118,168,244,249,141,163,54,116,210,223,2,232,112,158,34,6,
233,152,103,120,133,239,194,180,112,115,121,129,41,133,67,211,24,0,85,123,10,66,38,243,
193,228,87,89,84,84,118,216,204,237,241,245,100,185,254,1,231,201,7,132,140,22,238,125,
214,198,229,223,4,51,47,177,177,76,230,179,130,238,26,210,42,106,116,200,22,23,57,40,
68,17,16,80,190,71,2,239,89,173,192,65,103,164,137,86,229,147,147,66,225,14,143,95,
172,14,226,50,28,189,146,153,108,252,63,191,139,182,116,49,191,74,57,12,175,162,169,219,
218,220,116,208,70,176,157,69,203,221,58,117,90,66,126,86,19,3,30,48,209,252,204,205,
108,112,10,5,178,18,125,180,0,160,204,151,139,209,205,208,55,147,126,26,56,150,195,73,
88,58,205,125,18,236,73,129,42,162,159,148,56,77,173,139,100,37,188,58,112,140,190,83,
251,252,184,52,240,60,55,158,237,202,241,190,9,149,97,65,214,101,98,170,31,10,48,210,
203,134,158,34,148,231,20,12,242,245,7,57,138,150,158,79,60,60,1,126,234,85,28,232,
71,244,141,35,190,225,32,188,51,164,30,128,123,110,145,190,50,132,35,127,26,220,183,155,
53,64,86,206,10,15,119,10,37,246,195,46,156,220,48,143,55,82,244,218,184,26,1,29,
73,226,176,159,66,175,189,9,130,130,133,218,20,111,149,200,109,241,179,191,208,62,243,208,
86,180,210,120,236,127,90,37,31,65,20,245,51,195,184,120,71,69,140,103,30,213,225,221,
232,125,210,185,174,158,204,79,102,212,42,155,51,196,227,170,193,253,197,245,24,143,200,215,
11,119,255,102,84,34,92,173,213,139,177,195,113,89,135,204,214,62,71,152,135,4,166,169,
59,17,124,91,168,196,139,139,170,142,103,167,107,40,241,141,155,159,144,83,68,204,70,79,
69,105,163,197,78,148,57,149,35,108,11,247,200,161,230,202,185,222,216,237,189,66,245,152,
9,122,32,230,250,122,149,164,17,100,4,212,137,203,196,124,18,132,99,53,159,188,167,246,
168,20,150,143,164,236,17,242,31,30,180,87,116,207,227,229,97,101,99,146,195,142,253,24,
231,30,209,48,214,197,171,155,137,201,3,252,163,224,226,18,181,242,106,112,65,207,111,149,
24,45,32,206,230,249,206,250,56,77,194,47,234,125,191,77,68,123,254,85,87,208,9,192,
168,31,24,94,127,183,130,98,221,112,85,158,234,122,15,87,44,109,227,244,78,167,130,183,
13,237,137,197,60,89,151,152,181,167,73,197,212,120,35,215,184,183,23,196,120,110,74,107,
75,93,220,104,104,67,182,240,142,41,6,239,40,32,93,18,50,82,131,233,151,255,160,254,
241,15,100,102,208,105,26,137,157,126,114,191,115,176,248,87,181,190,205,162,125,42,108,91,
28,184,61,77,125,235,19,163,99,36,8,197,229,44,120,194,21,5,160,206,37,50,3,38,
182,48,33,7,159,68,95,18,254,114,97,19,52,95,161,53,109,34,159,25,69,114,118,189,
182,151,40,125,137,54,172,202,13,248,126,216,45,121,196,147,248,38,214,117,192,146,131,223,
45,169,56,210,208,171,154,64,150,38,106,212,102,187,46,110,233,144,10,171,35,190,202,98,
254,71,32,88,206,235,212,131,112,255,254,131,182,134,179,216,243,74,105,219,
};

/* fish200: 48484 bytes */
static const uint8_t lva_fish200[48484] = {
76,86,65,49,2,32,200,0,200,0,24,0,83,0,32,0,8,0,0,1,100,189,0,0,
0,0,0,0,55,71,163,8,0,0,0,0,4,3,2,254,39,34,31,27,32,28,25,66,
15,13,11,151,26,22,19,108,14,12,10,202,19,16,15,254,35,30,26,255,20,20,82,255,
63,58,53,162,49,43,37,255,65,57,49,255,125,67,10,255,43,44,153,255,83,72,62,255,
98,86,75,255,123,101,78,255,113,101,91,255,73,78,206,255,193,116,15,255,135,119,103,255,
152,135,119,255,239,159,22,255,167,151,135,255,128,135,229,255,182,167,151,255,196,182,169,255,
210,199,187,255,223,214,205,255,235,229,221,255,247,244,239,255,129,129,177,6,128,78,161,136,
77,5,205,21,19,152,201,72,169,46,226,99,157,138,167,247,244,216,43,241,184,13,209,102,
114,201,9,85,73,88,80,1,202,206,237,241,219,176,146,134,79,236,7,22,118,95,160,222,
25,198,246,118,120,134,230,225,128,197,72,82,247,205,156,181,183,222,74,127,95,123,92,230,
9,212,56,223,194,114,102,255,41,127,183,37,101,75,162,7,14,58,64,183,180,186,186,224,
150,42,184,222,122,213,6,43,17,159,131,27,179,192,214,0,127,227,160,146,103,30,162,53,
66,54,87,19,101,153,162,98,57,138,139,230,87,30,181,230,83,35,36,21,98,13,120,197,
39,136,38,50,185,150,29,240,131,137,154,27,87,10,71,144,131,19,159,131,207,182,48,183,
208,183,188,40,103,170,200,204,172,231,152,213,189,25,181,60,53,69,115,243,50,240,234,160,
18,207,136,108,126,36,10,239,94,179,63,51,187,202,238,235,49,73,175,158,21,197,63,58,
86,12,45,73,153,74,33,17,99,159,22,224,48,208,129,41,223,160,227,12,146,10,22,89,
74,109,70,200,69,71,48,208,85,141,170,148,32,242,182,244,193,7,219,52,80,215,240,117,
216,227,184,161,71,49,190,124,250,166,236,152,165,80,70,35,211,149,149,98,197,19,159,15,
24,156,50,227,250,31,241,144,198,27,213,113,121,110,123,75,191,154,211,246,144,71,220,200,
163,242,89,168,191,5,215,175,206,140,58,105,230,223,160,246,167,0,255,58,144,145,18,139,
143,46,113,33,161,47,174,104,250,36,114,218,191,175,34,91,211,65,59,1,180,242,192,183,
111,123,246,157,77,47,219,28,205,66,2,242,21,166,81,39,196,139,35,89,212,227,136,80,
201,183,177,93,132,253,111,41,29,44,6,21,68,150,232,213,143,223,80,15,164,226,119,132,
15,154,106,226,18,248,2,155,28,100,106,159,159,66,189,64,166,47,89,249,174,161,240,93,
179,32,112,129,7,21,134,80,121,168,165,173,177,213,197,224,41,116,235,226,189,202,25,96,
47,87,103,4,191,53,208,173,245,224,29,228,252,160,140,79,84,100,133,246,30,101,242,146,
124,230,4,98,231,8,161,235,144,233,0,169,188,243,149,48,56,163,127,3,107,46,31,215,
227,89,75,197,150,185,55,240,86,62,120,199,92,75,16,231,110,158,214,147,245,112,169,216,
161,177,72,139,113,220,11,208,196,194,87,202,250,78,21,155,23,113,65,141,7,25,247,97,
165,203,175,115,226,138,246,250,15,145,106,114,126,200,18,195,89,208,15,79,173,54,240,134,
87,238,223,254,132,32,203,111,145,100,94,165,119,60,80,85,43,253,249,230,151,223,196,48,
148,8,230,184,60,65,106,190,22,119,200,137,34,22,63,135,162,224,115,154,202,229,167,128,
240,71,55,230,214,212,230,105,217,11,237,68,105,117,82,165,6,14,90,110,200,172,120,180,
255,88,156,148,66,56,39,249,54,33,204,109,224,138,171,23,157,196,6,143,39,215,103,254,
144,90,52,182,39,192,95,109,248,198,49,94,113,119,149,253,124,58,244,243,237,61,54,78,
227,20,36,55,67,122,172,222,146,38,255,189,130,0,54,59,22,114,244,80,20,200,198,145,
74,136,102,45,168,202,130,71,247,2,182,90,190,53,12,139,15,131,225,49,30,206,147,157,
24,94,202,140,55,117,35,177,32,99,26,79,197,182,22,228,134,25,76,206,122,3,215,107,
247,41,243,51,249,195,159,122,185,234,245,161,36,124,142,221,233,139,78,196,174,99,199,252,
163,129,19,134,94,231,167,68,0,251,128,166,119,172,13,23,36,183,72,67,45,115,230,21,
66,65,14,10,227,149,62,17,190,75,154,67,233,165,165,12,8,242,47,188,220,10,195,10,
70,54,49,38,208,100,152,243,0,201,179,128,82,251,8,84,10,216,155,118,102,36,98,184,
80,49,18,136,237,89,47,190,41,213,232,130,169,111,165,150,38,40,83,52,120,222,148,102,
109,34,76,99,87,46,125,27,78,128,81,142,47,5,199,140,18,55,136,133,69,79,136,91,
224,241,51,244,83,232,44,21,111,214,219,131,37,86,143,200,43,21,7,251,149,190,152,248,
5,129,109,177,4,36,96,155,58,214,200,131,118,33,127,24,84,0,136,152,180,216,79,235,
165,97,66,220,38,93,127,248,159,70,74,132,127,137,201,84,18,52,252,5,224,0,152,215,
44,145,66,139,139,35,45,74,159,74,173,130,102,165,205,249,186,177,122,45,148,35,87,155,
5,205,189,2,154,253,59,172,165,115,73,35,80,31,247,97,154,164,203,124,76,134,166,194,
135,157,181,134,5,144,246,241,21,39,126,164,195,74,35,212,111,124,178,220,147,31,97,168,
92,176,210,4,186,127,114,172,159,22,135,201,111,116,23,164,83,187,52,16,21,203,27,114,
252,10,28,49,95,110,133,211,22,131,134,163,4,29,23,5,125,97,218,71,98,108,11,19,
245,244,166,170,31,72,7,239,182,44,248,207,157,254,243,166,29,178,42,9,66,144,22,242,
138,88,177,79,64,83,85,202,235,228,136,30,136,206,213,127,42,97,122,210,100,159,141,202,
129,0,34,19,228,27,141,73,22,47,229,103,135,238,113,127,140,142,5,137,205,19,130,17,
23,1,134,14,181,173,68,173,193,246,88,164,66,47,251,73,3,26,0,236,203,172,140,180,
70,174,42,45,171,172,31,223,103,228,170,126,42,140,132,84,77,85,103,176,99,101,55,5,
137,154,7,200,228,231,250,44,51,197,240,188,199,195,81,221,202,232,6,233,100,41,233,35,
177,59,74,73,30,220,39,174,231,39,18,130,171,53,5,14,230,227,87,210,185,74,43,251,
204,57,163,217,16,71,190,209,77,83,161,57,126,220,239,58,217,194,146,147,234,219,131,71,
205,63,124,107,80,178,58,7,218,99,234,179,103,120,108,228,149,155,168,142,42,67,32,185,
15,144,193,21,185,134,67,129,176,208,87,46,255,40,217,192,106,126,234,54,82,160,111,29,
48,161,97,112,26,164,131,128,151,129,234,172,15,40,228,246,47,140,28,180,149,94,2,116,
246,82,202,113,36,254,82,52,9,83,93,128,16,180,217,160,187,220,170,46,225,254,150,209,
171,151,2,47,210,55,123,11,182,215,3,254,197,78,63,113,122,109,187,85,167,251,158,14,
196,191,216,20,52,106,255,249,140,69,119,197,242,189,143,132,158,2,44,198,156,222,237,155,
145,81,191,4,26,225,104,137,3,247,53,234,178,217,229,133,101,109,210,30,40,163,52,102,
195,145,13,7,109,131,251,43,240,154,28,179,132,0,105,48,194,13,109,123,28,3,163,125,
129,13,248,160,224,3,55,0,221,15,199,236,74,99,236,239,238,94,107,170,89,238,186,44,
0,243,142,148,149,115,248,71,211,181,236,37,120,69,242,113,68,101,95,72,110,22,207,63,
174,254,48,183,174,205,172,17,50,66,136,150,165,210,64,63,204,49,246,88,25,32,223,64,
81,248,105,219,131,94,242,231,21,110,3,86,54,240,176,243,193,245,14,241,0,239,85,149,
134,96,219,29,4,185,56,36,43,222,207,167,192,115,161,198,121,25,244,50,200,108,156,221,
54,130,239,94,94,42,37,174,183,50,246,16,148,73,4,98,61,85,32,247,171,190,21,122,
69,106,231,100,111,16,67,101,37,249,40,184,17,57,235,126,196,131,132,147,49,112,192,164,
238,163,164,101,36,233,194,95,24,5,30,111,181,224,225,142,101,37,89,252,183,172,136,22,
251,106,69,210,221,164,92,236,140,226,3,225,118,161,128,216,64,230,218,124,154,171,67,14,
205,31,54,190,57,101,210,65,29,45,193,237,118,241,107,238,41,177,199,179,190,99,159,106,
79,19,216,143,103,206,151,192,34,75,140,255,51,42,232,93,2,211,152,108,1,14,123,165,
170,139,249,197,1,81,146,8,227,219,90,253,73,208,172,107,1,217,40,100,177,139,69,69,
188,213,187,201,109,8,107,66,93,34,223,175,186,173,255,56,174,176,109,177,228,218,84,14,
9,88,243,35,36,191,146,115,50,195,36,166,222,225,197,141,202,87,104,85,94,47,203,48,
193,209,216,181,45,220,104,194,71,87,87,21,87,148,100,57,78,209,121,95,96,148,83,212,
131,177,83,2,131,205,178,75,66,190,23,141,137,172,184,46,90,97,9,125,23,33,252,162,
241,205,193,251,252,26,151,24,80,33,215,188,32,168,49,53,218,247,148,208,69,101,170,137,
48,180,189,84,17,216,33,144,11,12,55,224,10,162,202,182,136,147,104,52,162,106,94,245,
221,104,139,117,3,208,133,212,72,198,89,43,220,234,178,35,221,63,86,11,173,223,150,42,
213,213,223,30,132,61,133,84,1,222,109,10,131,70,65,226,203,2,97,135,67,24,231,149,
51,29,250,249,124,88,97,175,1,95,218,118,82,144,61,179,201,137,252,233,253,65,37,96,
92,105,172,37,143,91,35,39,214,147,24,206,241,141,95,209,123,58,117,174,136,85,140,140,
51,213,196,62,37,99,118,198,35,173,201,207,98,83,213,187,170,237,42,151,144,44,205,182,
42,42,228,248,42,87,20,102,184,157,45,9,248,176,156,32,114,4,118,8,99,132,47,199,
108,35,130,49,91,112,162,182,67,180,2,227,169,150,210,92,151,143,143,111,92,30,100,46,
231,10,8,188,161,38,244,216,93,166,186,144,211,111,68,251,66,131,55,246,52,80,239,137,
136,14,48,88,122,69,8,13,204,157,156,192,227,138,7,128,181,227,219,154,91,206,104,10,
144,111,216,250,49,196,167,160,242,91,235,61,55,247,237,130,27,62,46,79,224,216,119,190,
233,126,114,170,184,239,146,56,4,39,241,48,104,53,155,190,67,151,173,190,231,62,5,135,
206,254,159,122,232,213,203,106,216,170,62,1,96,121,190,57,47,251,135,43,177,215,102,157,
203,39,69,210,217,242,204,19,68,214,144,173,59,64,208,9,176,179,111,91,249,88,180,49,
235,37,37,56,85,252,224,241,4,151,247,65,204,241,94,113,141,41,232,238,152,87,208,149,
139,163,144,128,192,73,68,28,242,90,191,18,218,18,175,98,25,253,139,22,53,245,198,48,
13,250,140,173,200,179,180,88,239,142,154,80,57,215,234,32,97,46,126,42,149,126,213,42,
135,219,8,210,174,200,180,17,155,1,114,187,152,234,72,237,114,69,69,242,239,30,245,0,
196,121,66,116,103,14,73,255,209,163,150,214,46,59,252,219,68,147,135,27,181,53,74,242,
71,182,45,219,182,164,222,44,162,223,55,114,252,240,159,128,131,173,177,255,154,175,154,208,
253,186,77,79,119,42,95,145,32,75,21,195,196,235,132,203,151,130,72,15,182,172,132,136,
197,82,223,24,55,195,165,177,42,219,29,191,74,17,201,81,28,34,204,76,57,80,37,75,
47,208,33,169,214,127,204,28,213,113,97,91,20,236,246,209,220,157,54,222,65,6,236,152,
86,125,119,88,248,6,31,46,57,173,15,161,225,89,161,205,5,141,32,63,245,45,118,241,
115,157,231,73,136,225,55,182,229,40,108,96,232,203,249,240,121,255,70,227,225,200,213,244,
227,244,40,211,114,251,37,88,87,134,28,93,67,232,32,1,235,22,199,227,124,203,32,252,
201,19,53,146,231,231,232,191,98,89,36,81,226,7,77,12,42,161,244,86,135,234,66,70,
177,18,197,36,39,58,153,239,159,194,127,254,149,147,141,208,10,230,184,57,245,166,149,21,
9,26,151,157,187,50,250,38,117,220,98,121,13,233,109,101,49,194,131,193,49,149,236,206,
165,13,240,161,231,118,209,144,6,96,214,130,95,80,195,102,80,227,40,240,252,164,226,243,
15,96,239,39,91,236,41,99,116,23,112,7,196,163,90,22,120,3,12,34,105,50,255,103,
70,23,14,89,161,7,97,239,171,52,123,203,201,64,182,178,18,129,246,46,54,42,217,84,
171,1,191,23,36,186,102,85,152,142,203,238,81,187,59,207,216,152,154,10,255,115,83,157,
66,132,51,237,109,87,115,199,9,162,89,107,44,166,89,82,44,249,93,199,100,71,130,212,
118,231,223,65,64,213,126,13,195,231,76,203,199,238,233,102,180,203,65,130,203,42,132,235,
18,210,104,150,124,100,221,192,14,89,96,139,32,208,77,10,155,68,170,86,20,171,237,93,
92,119,111,141,68,109,116,70,230,122,226,9,167,87,146,12,114,139,247,44,37,60,14,195,
71,183,14,103,64,243,226,155,204,221,111,213,103,48,35,181,30,214,1,182,157,46,231,193,
112,211,156,222,67,254,153,29,218,213,217,108,92,174,45,132,214,196,17,128,11,194,178,243,
182,94,252,174,150,110,247,232,4,148,73,127,70,16,163,15,163,115,203,165,49,14,106,120,
29,135,0,193,66,244,40,186,153,243,46,12,133,73,204,140,142,9,143,232,54,78,97,202,
175,50,106,91,194,86,82,176,4,91,253,131,95,209,144,23,11,167,175,2,111,247,112,224,
32,198,130,229,69,95,249,27,68,156,35,138,23,78,103,12,212,252,43,94,188,157,104,135,
88,156,183,144,75,21,5,251,12,62,118,83,142,83,106,200,38,177,17,41,58,158,97,98,
146,42,117,37,3,197,108,47,150,2,159,240,252,161,91,181,41,49,151,212,189,243,161,149,
208,203,123,149,38,73,70,16,125,107,65,208,170,243,140,177,221,52,255,176,238,11,190,232,
203,71,38,245,184,230,232,69,122,205,79,172,138,188,151,159,228,11,170,48,125,192,124,212,
73,161,132,246,238,215,19,146,22,133,46,81,77,182,179,86,160,134,43,78,66,113,123,3,
107,84,76,93,91,188,129,15,162,214,87,21,149,113,226,110,180,226,229,90,170,57,126,163,
137,144,217,219,39,38,133,124,108,36,55,198,93,6,222,31,133,237,85,116,208,55,59,64,
191,102,16,58,45,255,64,41,10,37,60,158,35,122,1,166,6,23,157,236,212,60,59,218,
117,220,41,129,53,208,59,65,226,128,235,7,109,48,152,234,156,58,1,210,254,217,182,155,
224,250,55,242,132,50,202,160,70,216,41,196,206,138,172,252,183,231,88,240,109,70,108,112,
195,169,203,106,31,1,199,98,53,188,86,90,227,147,144,89,64,107,229,186,16,159,233,62,
148,81,226,164,75,128,138,37,182,117,132,88,200,100,219,79,246,121,13,107,191,38,139,215,
112,135,50,149,43,252,122,170,12,222,97,136,116,50,223,242,221,246,155,149,5,121,7,66,
167,99,118,70,213,163,210,34,36,103,238,209,87,24,245,121,157,222,175,80,68,128,50,125,
106,251,63,234,1,238,24,155,81,251,165,3,150,114,164,53,66,201,148,56,28,143,232,220,
202,188,219,10,41,190,238,2,144,227,208,124,250,50,186,152,80,215,77,7,165,237,215,154,
249,172,56,242,77,190,123,57,219,192,137,153,154,136,240,4,94,14,167,33,1,5,118,40,
164,220,198,66,215,141,66,232,148,59,230,155,20,199,26,71,155,120,174,172,219,110,91,217,
150,250,44,114,184,102,184,181,205,243,17,4,197,162,183,240,104,67,201,70,225,116,192,102,
58,232,178,111,162,204,234,195,142,194,232,29,160,161,234,46,220,226,162,229,222,148,64,216,
165,212,100,216,90,180,38,211,78,227,178,173,236,28,57,43,63,232,43,92,31,225,209,230,
101,119,42,153,46,17,201,239,244,156,164,219,151,230,237,25,10,2,60,10,113,0,45,157,
132,65,238,175,115,35,22,31,129,240,55,161,61,29,110,85,11,101,184,153,251,132,100,147,
254,157,97,39,214,128,230,8,100,166,60,22,156,225,128,64,7,116,53,127,156,159,175,248,
241,210,133,46,58,88,127,190,250,248,185,91,158,205,185,7,166,255,235,220,222,205,38,103,
185,180,83,124,90,150,235,115,98,221,145,99,125,193,89,133,21,151,61,223,27,158,255,39,
79,15,130,181,244,118,213,19,228,41,52,196,143,157,139,246,187,124,204,241,243,45,201,94,
49,163,62,121,205,1,233,3,36,29,30,44,127,109,233,34,132,133,111,221,236,232,98,225,
99,240,248,144,35,223,199,90,255,77,102,122,135,161,44,141,18,144,167,18,156,118,202,19,
43,227,165,59,210,43,117,29,252,85,13,221,189,127,251,84,176,85,162,164,17,220,170,65,
86,99,36,191,176,152,192,29,159,37,201,44,246,241,189,16,233,219,50,3,93,128,181,206,
41,214,134,199,43,82,105,222,246,140,72,235,211,107,219,170,57,49,232,170,190,60,147,154,
82,2,11,151,236,145,66,52,64,27,230,131,182,83,115,248,206,204,117,142,202,21,25,87,
202,230,186,18,7,187,46,152,77,183,190,61,167,112,177,195,166,148,17,142,128,52,250,56,
27,190,244,121,101,177,195,220,181,88,86,36,53,94,153,86,180,119,24,43,239,63,41,56,
188,150,34,178,63,221,194,59,174,182,234,100,168,86,67,49,46,126,239,194,148,181,47,221,
145,98,52,29,106,206,255,35,247,69,199,183,248,34,55,174,227,16,182,119,49,212,170,105,
0,67,122,134,232,248,61,154,170,166,152,114,173,139,8,55,253,151,55,101,138,97,73,156,
204,224,101,9,121,169,32,234,248,210,141,99,177,53,97,2,221,186,45,219,35,137,118,152,
223,132,146,140,14,73,128,78,222,182,187,78,189,206,14,37,245,133,98,66,131,80,156,226,
139,192,88,245,119,10,39,184,170,54,254,121,127,91,171,106,222,160,53,136,66,19,20,74,
66,87,94,84,100,105,62,82,119,35,114,172,161,57,212,178,15,86,226,153,226,88,219,75,
184,35,72,60,216,1,155,243,115,36,156,177,167,115,247,200,211,230,113,221,54,116,64,205,
254,192,204,154,57,240,206,232,110,197,212,250,121,69,160,40,162,189,230,123,44,204,112,47,
204,71,161,249,4,20,133,158,40,19,251,98,36,214,19,244,119,176,176,33,78,108,153,58,
138,241,122,129,251,41,229,51,228,233,158,15,65,5,132,233,164,115,209,134,40,246,134,120,
85,214,21,132,113,56,121,5,174,214,56,50,71,240,6,120,85,205,208,40,151,243,209,82,
185,197,166,36,253,252,44,234,163,69,214,90,211,67,149,12,46,192,33,177,225,233,35,27,
127,215,196,178,43,52,44,61,82,122,16,9,24,193,4,126,131,15,50,84,212,14,145,16,
33,154,236,65,33,234,18,125,186,91,27,45,37,63,254,76,255,71,166,96,180,246,85,119,
170,8,199,173,244,178,111,204,49,226,222,120,57,90,17,114,203,86,179,164,37,250,238,189,
119,43,151,8,130,189,144,251,52,85,252,29,71,57,11,44,166,80,168,241,247,156,32,103,
126,173,115,180,41,46,150,168,131,245,119,177,104,135,146,231,95,147,36,251,233,231,225,82,
203,239,88,95,252,178,106,198,236,235,8,104,122,49,149,110,165,137,221,184,132,13,189,169,
38,173,217,76,112,24,105,38,20,107,237,212,240,57,164,162,62,9,21,1,23,66,131,120,
48,156,43,19,83,99,241,119,40,6,231,43,31,122,84,20,59,177,118,169,171,45,226,178,
98,122,90,24,174,220,37,219,61,171,33,50,156,73,9,81,16,53,185,29,249,234,87,239,
226,134,76,213,81,48,210,100,234,28,118,216,189,122,112,103,88,43,248,9,168,157,30,100,
105,37,133,185,159,65,30,143,41,141,184,4,72,83,141,22,228,43,99,234,231,235,69,202,
202,151,206,30,135,87,13,185,107,215,121,131,133,107,253,173,187,196,47,228,29,68,206,71,
189,228,157,186,145,227,115,79,157,157,117,120,63,58,23,109,23,243,140,244,72,215,113,70,
252,106,155,255,27,37,194,237,25,72,160,225,58,207,136,23,62,154,24,254,120,254,176,143,
79,86,100,14,109,6,231,146,59,122,179,197,80,242,24,195,37,50,88,239,184,180,251,17,
83,254,184,213,217,123,246,241,99,45,169,215,163,97,83,202,31,118,179,235,140,86,72,249,
121,242,237,57,142,244,74,102,168,231,178,222,229,229,240,82,141,234,185,31,200,173,218,40,
252,179,250,254,39,86,12,90,131,234,233,115,63,143,84,148,136,42,125,79,8,172,2,142,
54,108,102,210,4,75,26,118,116,72,35,76,181,107,3,197,1,54,130,124,134,206,125,149,
92,23,150,218,222,189,185,22,129,2,47,179,135,180,215,206,185,83,20,3,209,91,98,187,
206,214,191,57,177,193,211,96,92,253,141,156,164,24,174,38,212,72,194,231,85,181,168,44,
171,183,233,120,89,150,118,163,92,189,242,163,31,129,241,185,20,249,234,55,87,167,127,245,
12,145,192,148,113,246,9,114,106,218,155,105,167,196,234,82,11,76,128,230,14,58,149,47,
228,146,55,116,11,71,37,159,108,163,103,211,80,234,10,46,187,139,211,229,13,164,48,121,
198,181,90,231,96,2,220,52,11,107,59,21,210,96,199,4,65,167,250,120,243,206,184,198,
229,67,180,209,9,214,109,152,18,181,180,78,110,248,232,188,36,28,48,33,229,65,251,244,
48,52,72,106,241,38,51,172,251,227,164,243,131,185,156,222,26,68,172,34,169,67,95,240,
131,48,175,14,48,241,178,238,175,104,44,217,200,78,209,79,188,113,64,128,254,213,139,141,
17,216,14,31,212,53,3,62,223,150,195,179,163,192,235,38,213,165,172,84,12,156,80,239,
214,144,228,95,66,232,247,47,240,38,236,251,45,80,15,70,208,11,12,236,138,255,136,248,
21,32,12,253,70,77,124,201,231,13,140,132,109,9,153,253,38,91,40,89,229,99,25,112,
62,69,81,114,103,209,237,24,188,193,91,220,96,161,102,141,33,24,54,44,237,135,117,174,
175,162,44,25,136,204,17,32,73,17,200,242,158,79,62,86,32,23,205,245,11,61,92,36,
238,114,46,248,210,226,165,64,84,5,217,128,5,42,85,29,97,106,191,115,70,37,165,134,
139,155,222,45,97,99,175,137,239,247,238,200,161,8,52,141,88,62,62,175,38,67,169,210,
232,194,74,172,106,61,73,52,83,67,236,125,245,95,190,20,158,15,238,108,234,45,227,37,
67,7,197,104,163,225,253,189,193,75,59,182,71,28,100,96,242,93,202,89,234,67,75,33,
88,248,0,21,32,235,245,34,69,165,76,90,214,97,75,239,40,195,79,206,72,8,159,209,
5,23,0,134,84,84,188,167,188,47,240,179,218,8,176,64,97,99,98,49,21,129,237,193,
59,132,146,143,150,63,233,124,150,73,52,58,112,51,115,3,90,46,11,181,84,67,110,211,
160,31,115,204,229,223,102,75,103,239,121,66,3,154,60,243,246,179,143,90,219,133,231,102,
105,118,142,71,85,228,110,207,249,177,40,160,171,25,108,171,62,186,182,131,71,218,194,204,
229,183,159,103,192,20,25,115,0,83,156,20,94,80,60,233,115,42,126,30,154,26,46,114,
228,66,249,216,85,52,10,68,105,65,191,139,91,141,226,23,12,67,76,227,176,196,195,154,
71,82,207,20,99,66,143,189,230,129,204,131,182,8,58,82,172,152,133,21,32,7,65,87,
34,50,12,139,201,195,220,84,120,44,255,37,173,159,100,154,58,96,178,94,152,71,208,23,
80,239,38,76,50,210,120,6,248,228,41,248,224,119,102,186,3,181,132,243,210,34,27,5,
66,185,112,135,35,231,161,216,192,126,69,175,213,23,169,15,193,83,203,236,129,23,244,9,
157,164,3,189,165,154,215,4,62,114,142,198,67,67,166,128,178,109,73,106,147,137,98,142,
204,223,217,28,69,198,108,97,251,104,164,123,108,105,65,31,255,32,52,248,115,255,103,50,
214,218,10,101,206,1,156,153,227,159,184,221,239,230,44,252,36,123,226,103,74,251,68,41,
190,222,190,32,244,151,43,161,153,146,207,3,26,93,167,138,37,140,170,121,63,187,30,244,
213,219,43,74,112,23,50,108,35,243,142,254,132,107,54,33,183,105,193,73,196,120,174,84,
170,77,50,17,176,163,152,77,133,54,4,16,135,39,11,6,117,169,60,147,145,2,150,48,
250,47,38,194,129,158,255,226,75,144,226,88,99,134,9,24,142,113,224,201,109,156,232,47,
10,220,5,17,147,54,143,221,94,140,75,158,255,241,26,156,62,136,53,103,56,84,77,239,
15,154,182,59,167,37,97,138,1,8,51,69,169,224,246,109,25,101,184,213,154,103,31,202,
197,48,189,208,103,208,55,181,195,85,120,22,230,195,179,133,239,94,131,144,45,79,248,237,
196,49,158,245,201,89,119,57,4,28,192,59,248,178,183,182,104,255,48,54,238,89,139,113,
206,148,148,137,81,169,190,29,126,79,100,19,40,77,111,185,136,205,53,130,106,228,207,137,
155,22,119,214,164,56,155,60,161,128,254,45,44,235,125,171,57,105,37,233,115,227,184,53,
151,192,79,195,162,246,40,74,108,148,180,168,114,154,93,41,221,146,207,245,209,146,64,65,
137,136,4,204,129,190,132,127,147,46,16,17,108,91,231,106,242,90,44,166,78,156,123,185,
179,244,88,23,53,86,183,120,207,205,68,211,10,126,10,112,135,41,133,152,114,245,38,124,
133,184,239,68,72,62,11,40,187,159,52,174,54,204,92,197,144,200,171,185,71,121,117,243,
216,18,77,220,229,215,30,204,4,70,3,71,84,140,84,202,226,72,164,91,254,243,101,189,
39,221,214,99,4,126,65,44,19,139,235,164,215,126,31,253,73,88,67,226,54,165,202,248,
135,77,116,165,41,167,3,203,12,255,219,217,39,104,102,156,89,109,135,83,13,169,196,103,
18,154,151,172,167,155,83,76,242,207,129,91,53,54,104,87,218,126,187,248,210,195,249,74,
251,139,109,180,113,241,55,179,53,187,171,167,106,15,229,136,219,44,15,91,4,201,198,3,
212,174,41,173,199,111,178,97,242,56,42,213,129,193,119,181,31,208,231,197,41,72,120,14,
253,68,253,185,23,98,27,1,107,144,123,153,149,150,55,193,171,160,48,134,73,226,134,237,
234,83,243,209,9,118,123,141,49,145,85,142,37,137,139,210,108,52,25,222,81,30,122,40,
138,38,110,134,216,224,37,107,192,71,202,233,53,223,247,158,83,121,152,28,227,84,71,41,
151,132,139,155,255,30,194,126,155,27,6,255,77,221,160,164,6,82,156,233,230,245,129,86,
43,18,247,51,210,156,195,219,135,28,119,189,204,177,120,232,14,145,204,200,111,212,151,82,
228,106,158,188,102,133,186,63,76,252,5,5,208,193,220,219,135,176,113,52,2,86,64,221,
237,51,21,116,50,85,119,47,99,191,108,196,120,93,75,141,56,193,87,36,44,145,22,23,
189,41,41,168,52,191,137,191,24,229,171,70,234,242,172,155,142,94,53,208,121,77,42,138,
100,15,88,77,247,249,22,229,105,76,227,199,170,40,131,221,16,156,41,8,253,221,23,91,
175,118,107,160,98,212,26,217,1,251,61,88,171,222,11,48,39,136,164,111,190,5,219,252,
145,197,163,78,57,251,158,108,8,36,228,12,239,180,212,53,106,204,46,155,3,95,172,210,
249,52,153,20,145,42,158,147,187,242,164,230,179,93,52,123,34,48,251,48,63,34,135,11,
63,152,173,203,227,165,82,207,173,107,152,255,154,50,203,91,230,108,217,19,128,205,12,31,
172,57,113,245,2,137,244,203,94,96,152,39,250,98,138,248,199,170,130,26,181,150,138,231,
83,117,169,222,92,198,111,97,178,222,38,47,24,13,180,164,109,80,180,146,118,227,171,47,
153,107,194,38,251,25,243,193,53,17,229,152,98,128,49,222,190,84,69,71,240,10,97,166,
235,60,65,125,243,212,130,144,15,148,58,44,6,227,92,138,8,236,240,47,238,178,189,75,
148,170,63,66,158,1,144,153,168,253,222,121,74,188,44,62,131,117,69,7,35,155,63,223,
24,212,188,39,171,248,107,250,5,184,241,69,196,122,56,15,108,14,120,181,241,48,44,198,
177,13,71,121,233,161,142,96,51,221,10,244,138,73,121,124,92,106,100,36,251,35,190,88,
33,108,78,10,245,29,157,71,233,33,27,155,26,109,90,42,237,74,65,187,201,246,235,242,
194,214,217,41,32,175,208,40,107,156,139,7,238,36,24,212,76,109,140,133,104,101,184,4,
160,3,250,149,128,105,125,104,84,244,86,221,49,18,93,251,119,153,201,241,110,11,24,193,
109,6,84,20,41,98,1,133,231,8,60,63,43,54,159,37,142,17,91,116,233,201,98,70,
108,82,219,42,187,197,152,209,206,211,137,85,75,53,3,84,226,177,99,222,193,117,178,246,
133,114,15,106,223,150,178,252,26,83,225,18,196,203,251,11,127,31,79,247,46,231,77,23,
0,51,51,10,1,56,226,217,109,70,15,68,156,130,51,93,202,103,212,60,77,110,113,222,
43,208,203,122,142,88,239,198,24,17,64,131,5,94,199,233,150,36,31,180,69,25,114,75,
124,77,89,232,114,68,85,227,141,105,20,72,158,126,205,155,142,177,207,131,22,219,144,146,
64,194,214,65,252,69,226,26,239,132,115,100,98,54,11,90,5,162,46,248,97,92,220,63,
106,81,131,134,173,65,54,227,215,111,122,95,80,131,211,195,182,230,12,186,218,133,59,194,
47,173,247,193,196,93,234,136,120,108,25,198,123,187,60,16,174,122,33,67,138,170,215,67,
81,246,58,121,164,223,197,234,100,174,141,108,103,3,76,194,92,133,57,217,95,199,110,11,
105,146,46,241,24,186,40,2,215,167,140,89,76,253,132,92,74,246,195,49,213,9,173,163,
164,23,13,171,63,56,177,166,67,54,52,150,39,17,60,43,248,223,53,252,218,177,228,151,
32,31,164,242,105,76,160,158,161,102,102,92,114,38,121,147,64,10,45,177,85,52,139,69,
8,233,200,81,225,254,175,92,95,161,231,125,12,202,128,108,107,84,41,81,107,74,88,118,
171,242,225,194,252,141,67,29,189,136,92,88,223,94,219,44,156,96,76,224,111,136,38,200,
104,124,83,192,98,187,163,139,67,50,108,108,199,226,43,136,170,3,220,63,29,116,25,147,
243,98,93,170,201,5,150,104,85,113,250,18,248,56,246,250,58,74,187,202,155,0,147,203,
234,125,55,137,53,97,210,208,228,28,73,155,153,104,130,164,106,16,223,6,26,200,168,233,
147,232,12,114,50,34,148,38,233,251,162,135,183,204,3,197,10,172,251,205,160,181,16,132,
215,85,35,176,84,247,3,78,134,230,136,180,154,44,33,109,241,211,212,136,85,230,235,155,
127,139,138,87,162,225,84,228,13,181,248,46,140,136,140,237,194,211,65,216,71,58,235,197,
71,81,201,90,27,227,44,59,44,29,46,120,116,75,219,123,193,139,148,240,117,40,141,197,
168,32,154,222,130,53,67,249,4,8,133,58,95,21,210,52,85,173,98,212,14,151,95,73,
35,192,120,54,123,178,152,192,33,78,252,150,92,63,202,156,52,75,59,169,22,122,167,217,
250,152,147,234,7,94,207,240,20,214,235,8,96,73,184,107,148,29,241,18,93,229,16,125,
214,55,112,94,41,168,107,171,177,17,207,6,189,24,158,112,78,69,241,217,113,93,57,178,
119,175,179,172,214,193,34,204,118,3,112,219,160,71,81,58,18,180,250,10,78,185,121,206,
31,104,200,241,100,115,69,31,161,63,252,222,53,58,196,255,61,54,105,82,235,225,20,208,
90,228,217,160,13,102,33,28,129,233,128,69,147,96,115,61,243,54,197,155,163,118,218,215,
143,150,109,69,28,54,14,168,231,47,217,21,183,158,31,217,154,184,81,81,0,204,201,110,
164,150,203,158,179,98,33,183,150,100,122,97,144,201,198,202,160,167,192,215,114,110,114,197,
22,39,186,167,50,95,196,56,115,151,176,116,17,254,254,239,43,33,94,243,156,25,231,52,
36,124,198,87,17,100,96,69,119,165,216,87,67,111,20,143,202,161,125,83,97,30,147,109,
85,191,193,248,246,227,206,77,58,116,80,234,1,214,166,127,59,116,225,160,178,71,160,40,
207,131,100,13,54,164,104,0,120,6,27,155,216,29,123,26,83,90,110,222,168,22,236,205,
53,149,250,47,249,111,140,90,16,228,162,125,37,196,40,231,223,136,217,12,20,223,26,16,
70,190,26,86,35,207,47,154,165,180,195,213,115,209,1,190,175,21,65,110,123,245,98,111,
36,219,131,20,60,214,66,40,80,43,185,74,243,240,70,239,172,28,2,219,134,112,68,204,
123,151,192,136,12,202,72,197,105,38,248,5,13,161,56,188,152,107,251,69,125,7,142,174,
58,220,223,95,198,211,240,116,13,208,236,69,108,228,152,171,173,14,194,71,193,153,251,84,
230,247,183,242,65,126,240,220,72,174,186,29,99,210,94,251,117,173,118,171,81,177,251,184,
165,211,243,217,90,129,100,226,27,61,180,147,222,87,108,79,229,110,177,170,197,173,199,161,
209,18,241,233,214,183,236,3,138,27,9,5,23,75,223,67,195,121,65,1,159,72,219,202,
5,225,60,124,58,65,176,216,224,51,136,18,187,160,146,241,50,97,149,153,171,241,85,0,
19,34,194,73,144,99,226,240,12,116,180,224,20,203,175,172,41,247,196,223,0,244,147,98,
188,47,99,63,232,57,175,26,24,141,32,88,18,156,178,243,84,189,75,110,208,91,128,235,
254,213,143,165,30,159,244,105,208,190,33,247,86,43,239,77,223,38,198,132,25,63,239,117,
211,94,116,133,113,180,73,251,106,4,215,152,178,158,91,148,244,40,91,38,145,95,151,2,
113,45,229,136,36,243,86,80,229,121,39,228,126,9,34,206,181,104,49,69,219,225,99,247,
129,195,211,55,240,115,255,34,205,237,79,195,51,237,55,46,56,95,112,1,22,3,148,158,
123,61,24,45,110,75,250,242,7,133,230,13,35,215,130,162,139,33,207,177,43,178,100,222,
114,136,197,2,178,171,215,239,52,86,109,187,34,102,8,217,44,182,144,79,77,190,106,214,
51,142,165,82,226,20,73,187,84,207,35,184,116,215,232,17,243,105,51,72,70,67,89,149,
4,99,8,196,51,101,87,244,110,97,226,106,80,125,232,83,101,142,220,114,210,160,37,184,
242,148,121,168,118,123,92,165,85,79,11,189,167,93,81,114,124,135,131,46,227,118,251,181,
55,64,13,172,148,129,34,240,77,157,82,103,149,205,163,175,225,40,42,136,232,227,16,145,
94,221,184,128,224,136,43,116,182,34,91,107,231,175,29,55,99,93,123,47,193,63,114,190,
47,100,217,208,133,127,158,42,241,41,163,49,106,3,88,80,218,107,87,15,127,85,99,177,
20,136,28,99,42,91,93,12,29,42,10,160,74,183,207,157,112,25,146,249,237,203,55,249,
242,113,35,177,228,205,75,127,129,88,192,243,151,184,115,133,54,202,161,92,97,241,72,100,
153,231,26,128,229,17,88,134,186,128,128,243,109,151,1,91,181,199,165,163,87,196,188,131,
92,153,73,221,231,163,139,250,119,188,81,171,41,74,205,19,252,210,19,72,206,184,226,152,
205,124,228,87,122,181,132,31,64,191,31,244,11,213,199,126,99,112,115,152,56,178,178,160,
116,221,52,121,35,227,105,182,29,214,174,233,223,250,102,176,240,243,75,100,87,63,199,198,
200,55,157,43,83,226,122,57,75,109,208,45,12,22,136,169,121,120,130,128,231,135,169,219,
239,155,18,31,123,154,183,27,131,223,214,226,111,231,171,120,2,17,234,190,52,86,183,209,
252,93,169,78,251,217,222,51,70,184,74,144,197,156,0,25,207,187,15,232,102,156,231,210,
56,67,161,190,222,37,206,25,58,111,226,211,205,158,169,162,132,72,43,179,96,230,182,45,
103,199,104,220,185,132,236,56,134,168,55,122,230,192,118,162,236,136,68,220,48,161,18,225,
94,46,188,27,80,9,160,111,159,142,169,54,181,145,11,122,32,32,231,81,233,137,19,168,
102,60,99,225,252,165,143,173,41,95,80,19,122,101,198,180,98,134,116,36,251,88,132,2,
79,14,98,197,231,67,0,110,20,71,32,95,24,154,194,29,157,115,180,2,224,31,32,102,
106,210,212,179,106,184,189,104,64,232,162,89,150,192,53,252,9,211,191,96,156,22,191,50,
215,230,30,87,233,70,215,105,172,41,210,45,176,44,43,140,97,199,69,252,48,102,106,214,
243,110,166,76,198,185,119,241,159,78,110,22,162,190,97,3,232,217,178,25,228,249,119,18,
169,248,221,167,204,160,206,195,46,50,209,64,91,238,129,157,230,67,17,245,251,135,89,52,
59,208,38,156,67,84,59,194,99,46,56,222,22,53,80,141,228,122,152,250,208,55,170,166,
5,140,33,201,66,102,237,115,106,200,139,94,94,43,86,92,236,2,91,156,52,237,33,205,
130,19,97,151,230,188,144,237,117,80,222,77,223,121,232,112,152,113,202,37,32,15,15,134,
134,20,180,27,72,103,222,251,241,173,93,212,40,130,124,52,6,190,100,66,101,167,131,170,
113,248,101,55,79,222,69,62,75,56,217,192,182,220,237,220,203,186,61,90,105,143,247,192,
229,108,88,87,18,252,254,159,20,159,53,161,223,58,164,205,88,173,141,244,27,177,60,122,
254,253,159,107,104,246,111,148,6,189,163,92,91,170,73,224,193,186,86,22,49,230,182,205,
140,134,205,193,183,179,81,29,230,74,124,158,91,230,77,123,137,112,103,70,136,125,24,157,
143,59,170,39,88,119,138,155,13,174,49,216,196,8,214,31,238,11,81,127,64,228,120,147,
220,68,96,26,45,95,200,146,255,28,161,90,50,177,137,239,247,71,4,160,170,235,131,36,
250,148,196,186,141,208,252,29,252,126,193,102,149,102,42,50,176,139,31,147,75,111,180,118,
15,83,183,86,201,203,58,237,134,218,44,125,168,235,47,247,222,169,14,54,96,191,180,219,
68,142,117,43,137,156,214,157,141,108,110,202,74,69,220,12,104,129,73,73,240,248,237,50,
166,128,192,243,236,50,221,30,125,119,103,238,83,47,186,75,68,21,237,8,141,13,204,33,
7,142,209,40,111,143,220,132,163,197,130,254,55,50,168,27,157,237,16,31,190,32,253,210,
45,154,59,201,48,178,238,205,176,158,248,251,243,87,149,250,94,80,89,217,123,54,239,194,
191,36,57,128,193,206,38,6,48,189,202,227,19,127,241,57,197,218,189,3,8,71,13,127,
36,145,163,154,18,68,168,38,230,148,4,27,245,215,205,159,246,78,165,114,17,229,122,30,
174,205,101,194,197,250,222,83,108,138,235,180,120,38,169,33,203,17,97,237,177,168,45,192,
22,20,82,16,106,55,85,100,108,245,211,247,90,13,113,54,240,48,201,8,52,149,12,124,
151,155,203,179,71,254,223,62,215,92,229,196,24,63,53,32,181,94,212,95,107,115,71,43,
108,109,69,90,153,173,115,112,152,133,36,151,92,222,189,178,180,138,1,176,84,69,128,30,
174,128,74,125,196,40,91,115,29,152,35,31,188,5,162,132,22,118,52,9,21,126,237,244,
199,137,53,59,33,27,1,186,30,160,207,156,125,227,247,174,238,76,197,66,113,193,171,243,
250,216,177,19,79,221,74,187,99,42,115,23,178,253,113,221,220,8,117,19,188,134,20,45,
25,98,210,67,109,217,149,210,151,51,140,89,66,205,109,202,226,46,100,183,135,166,31,32,
241,111,157,202,57,142,236,235,10,1,245,156,14,127,246,47,29,50,12,19,230,109,102,229,
96,91,131,189,249,135,152,231,54,102,200,58,80,160,159,203,234,66,48,129,59,232,83,80,
145,79,86,96,2,207,74,76,244,206,26,106,124,199,163,73,248,3,62,66,254,202,5,225,
27,96,9,224,220,52,6,0,182,10,34,16,79,143,80,169,117,39,250,72,239,236,234,202,
143,94,195,173,44,138,228,126,31,118,70,187,209,245,205,99,25,143,185,11,121,23,213,41,
129,65,169,217,104,14,167,247,44,137,187,153,192,149,117,117,136,35,239,115,248,170,88,158,
108,85,145,29,200,174,36,122,218,248,23,252,11,78,182,223,39,155,169,43,197,181,233,25,
131,216,28,34,159,231,127,234,26,159,252,138,227,68,199,198,73,61,237,50,50,220,222,167,
65,249,17,13,152,152,229,53,97,30,239,70,152,250,133,75,239,171,151,210,24,237,116,191,
135,204,75,69,182,65,155,98,218,95,199,6,89,146,236,20,84,34,116,111,155,238,200,176,
227,125,203,131,28,201,183,132,206,234,144,198,3,63,151,203,96,197,210,183,14,135,247,83,
202,25,150,154,238,21,49,219,121,93,88,99,37,208,36,107,51,156,113,220,178,40,201,45,
122,204,163,111,92,176,227,118,133,29,58,149,53,65,211,225,115,163,79,54,19,206,78,54,
127,188,40,110,185,83,237,211,190,195,90,4,198,19,243,37,152,147,211,22,13,76,37,27,
202,28,96,76,91,174,53,139,112,164,60,43,55,217,199,111,5,85,124,176,121,135,212,19,
127,235,83,175,122,217,169,77,218,99,180,99,119,185,46,250,11,163,153,242,59,134,193,206,
142,93,78,175,150,78,13,152,79,53,217,172,107,58,51,25,131,7,124,109,181,189,5,181,
87,20,47,97,171,167,67,120,36,29,174,94,136,117,205,16,185,179,55,148,148,145,102,202,
97,184,153,222,13,135,164,125,14,118,234,87,209,47,214,219,212,26,180,19,244,57,46,181,
122,21,18,244,65,127,248,82,234,249,84,78,52,203,37,223,137,24,15,182,11,212,123,75,
226,219,117,189,231,234,77,78,106,121,138,114,223,233,180,86,18,246,15,62,149,109,10,3,
102,188,220,29,33,156,162,100,131,218,56,61,48,171,118,120,53,126,40,184,235,229,30,165,
192,28,2,12,45,139,46,125,56,171,176,93,24,95,130,180,9,219,152,86,243,189,217,172,
52,199,248,175,43,251,188,181,108,180,211,222,204,196,14,94,98,48,11,78,128,114,211,166,
42,157,70,110,121,9,188,55,2,100,51,121,188,2,46,208,20,56,81,156,17,178,98,222,
26,2,96,121,141,10,246,181,174,60,179,13,210,251,84,185,154,133,233,9,236,120,162,38,
64,146,38,88,125,222,209,19,242,140,158,95,199,31,235,139,220,118,168,86,83,231,179,42,
147,204,68,7,213,217,163,252,20,41,203,103,183,104,81,181,48,42,84,198,5,29,200,114,
199,33,208,24,27,142,206,225,83,9,147,43,128,153,141,183,225,151,191,8,67,27,30,156,
181,61,247,56,77,143,109,167,180,108,172,251,48,51,124,44,61,55,44,199,17,105,90,105,
62,217,91,239,180,136,136,167,36,254,177,119,219,29,36,142,165,70,217,101,170,191,77,226,
10,85,64,202,147,213,236,241,211,42,13,52,11,21,200,183,210,13,200,165,89,219,43,176,
110,84,162,228,112,175,142,15,23,39,255,24,97,13,8,143,162,0,129,88,191,88,244,68,
95,79,134,244,4,66,31,30,9,112,238,17,232,65,184,191,184,193,153,5,78,52,253,45,
100,157,168,80,225,239,77,22,124,220,165,161,19,222,39,95,241,80,167,33,154,76,169,91,
207,146,82,167,222,144,133,249,69,89,4,23,167,216,150,233,172,157,132,177,194,178,237,69,
255,95,104,168,226,157,196,2,152,94,1,84,26,110,192,154,209,254,59,22,21,249,176,65,
237,88,156,223,168,42,39,2,102,157,44,13,203,0,165,197,206,50,47,104,243,99,5,86,
176,189,60,201,63,135,175,181,67,110,174,6,79,71,84,11,214,31,116,88,11,116,113,47,
89,3,91,50,104,40,169,201,18,97,255,73,230,50,107,56,47,224,67,43,15,164,217,140,
146,159,130,208,135,240,30,15,100,88,102,19,229,111,155,73,150,139,86,187,56,120,37,95,
174,174,107,206,90,66,77,26,113,114,198,165,132,108,6,110,69,164,215,100,161,149,130,213,
85,43,158,16,153,124,67,172,66,49,75,94,174,251,158,26,110,243,166,28,156,232,81,153,
246,192,247,11,72,96,224,16,183,30,199,69,52,26,9,212,156,188,209,242,138,131,209,189,
199,196,235,208,41,23,13,11,28,144,71,35,163,173,201,41,14,126,24,91,241,27,218,78,
140,135,253,224,208,58,197,114,102,161,127,103,102,28,221,95,54,125,35,162,11,166,209,101,
155,137,34,87,206,146,159,39,195,58,235,35,61,33,8,138,1,223,130,55,8,18,99,129,
124,197,228,36,78,9,192,104,255,46,97,192,177,2,116,54,237,211,15,142,193,216,9,64,
68,122,90,241,202,175,144,119,196,222,187,120,219,244,118,17,181,139,70,200,140,198,216,135,
233,163,46,127,245,246,113,9,43,49,214,76,33,148,69,50,74,219,235,14,197,61,160,252,
77,134,176,148,107,245,11,195,200,158,118,142,201,166,6,70,104,17,107,134,97,153,153,179,
244,1,222,125,210,98,7,154,126,250,217,163,58,40,179,170,49,219,6,206,232,14,47,45,
214,189,109,208,207,53,126,6,12,151,8,108,114,202,133,170,1,46,8,88,115,193,255,162,
238,223,200,225,205,46,78,52,82,197,115,74,246,74,50,39,120,135,64,38,60,47,127,150,
164,231,237,140,192,108,238,233,198,29,246,48,224,198,229,149,21,20,12,119,188,70,172,24,
22,79,113,202,33,75,235,205,16,53,173,101,100,92,53,234,79,134,188,173,83,12,212,31,
208,237,254,147,76,146,93,204,88,18,227,70,133,109,243,152,75,235,182,93,13,207,210,200,
119,121,110,201,116,146,164,99,238,112,4,174,13,68,44,142,20,117,208,233,200,85,100,230,
174,188,57,219,67,178,230,112,8,143,226,164,174,112,115,123,52,42,176,179,75,84,250,224,
212,215,90,76,135,184,185,174,42,230,84,7,106,229,101,78,112,165,194,133,211,143,31,59,
130,39,143,29,26,235,141,130,143,189,197,77,131,156,215,194,143,2,106,101,29,219,186,31,
224,187,115,119,238,22,89,140,94,189,141,177,113,69,4,111,193,131,253,207,17,139,135,61,
188,18,130,173,61,122,64,20,180,152,30,236,215,247,14,133,67,133,47,115,123,6,56,25,
14,100,33,151,151,80,209,229,125,210,3,95,190,22,199,169,171,131,210,154,220,48,253,63,
64,5,101,13,13,25,19,224,77,90,77,121,251,48,99,10,204,77,212,27,120,219,245,92,
224,54,65,245,138,231,118,19,107,93,234,57,95,46,195,200,128,49,110,149,56,224,10,156,
189,146,239,67,110,96,76,101,144,65,187,115,80,180,19,125,70,147,119,31,105,96,102,189,
218,138,182,231,253,211,116,69,214,5,16,148,174,142,30,21,131,242,129,168,47,240,185,89,
82,210,244,27,150,145,251,144,58,41,185,146,198,137,191,184,197,58,89,253,156,122,75,39,
166,227,252,148,106,194,115,31,200,80,191,15,131,132,179,151,20,48,65,119,162,177,59,41,
129,10,229,128,11,235,175,214,100,161,53,243,109,83,41,145,131,4,174,55,133,232,57,105,
26,210,179,15,182,204,57,79,97,198,81,165,56,178,214,28,35,102,215,177,138,222,66,231,
235,219,167,102,229,164,110,15,237,14,144,17,108,155,97,87,132,37,57,109,48,85,86,132,
38,204,57,118,61,11,202,45,9,54,142,45,101,250,158,238,76,40,116,111,137,232,183,251,
65,44,248,129,34,97,33,183,58,202,220,4,75,156,106,228,250,172,109,21,219,230,154,29,
129,57,160,11,210,150,6,52,3,162,21,246,106,191,208,248,181,131,231,4,101,74,236,37,
180,53,42,149,216,170,76,74,83,220,66,46,154,200,223,117,19,12,34,79,105,163,73,3,
106,253,179,44,95,83,6,228,69,203,220,161,164,209,129,165,116,229,238,161,68,21,8,70,
117,89,74,217,44,117,189,105,125,13,173,62,188,66,228,112,97,251,97,126,221,15,83,30,
78,93,118,59,17,200,170,128,94,218,91,37,112,31,89,143,190,3,247,119,50,105,27,209,
6,60,93,172,6,229,90,1,5,73,164,207,59,172,218,124,44,39,37,60,133,192,200,218,
53,188,147,36,6,162,41,80,212,35,210,63,72,66,44,85,102,94,158,242,116,45,248,82,
36,240,227,137,48,13,119,162,54,227,205,145,79,246,213,129,231,100,227,214,57,136,150,221,
2,121,151,175,246,209,223,180,34,143,188,240,156,171,106,96,19,182,121,196,176,110,9,38,
72,8,128,30,246,177,18,129,107,96,28,36,228,118,187,176,58,251,145,150,146,23,164,45,
122,202,53,132,181,13,44,220,11,64,204,232,149,164,225,162,240,245,97,228,18,80,190,131,
27,27,177,19,196,208,204,132,208,84,248,80,9,202,36,83,147,241,47,90,31,123,208,223,
233,192,208,126,232,45,236,175,173,61,189,1,99,22,155,127,79,107,50,96,134,89,188,244,
77,121,165,42,187,201,212,234,211,229,96,28,183,226,17,5,97,66,219,185,108,103,185,123,
101,194,49,109,24,89,168,196,48,100,35,160,191,68,115,236,38,103,192,146,152,193,66,95,
172,231,205,126,60,150,204,191,148,80,63,31,37,63,192,20,78,7,93,164,190,190,167,9,
124,1,226,206,123,103,222,233,217,128,73,233,151,130,113,126,22,208,61,166,5,182,202,173,
114,85,142,37,31,252,243,247,5,73,156,37,122,110,9,3,21,116,120,165,136,131,84,118,
176,53,252,72,208,161,183,146,183,157,29,21,62,155,153,238,127,54,57,20,137,66,182,53,
238,51,4,77,155,119,194,135,218,37,51,250,132,81,74,179,213,102,62,152,158,181,87,41,
18,83,196,106,30,224,170,88,52,175,134,66,135,122,236,70,217,221,157,10,147,223,202,243,
0,130,137,145,87,104,4,250,163,201,175,76,160,188,229,208,80,190,166,206,198,74,167,181,
44,56,50,98,46,155,42,210,91,145,126,41,141,51,57,48,193,161,10,193,170,18,74,150,
155,3,203,194,250,134,217,227,238,224,186,89,80,149,154,105,216,74,203,215,186,95,36,107,
165,148,170,15,134,214,22,75,111,145,108,118,123,166,239,95,184,233,78,36,176,25,108,242,
18,96,131,2,108,164,193,48,174,15,77,198,235,242,183,118,26,196,23,171,204,205,251,212,
41,177,44,202,49,182,115,227,4,225,74,80,145,67,105,4,171,251,117,16,163,86,230,167,
157,88,200,44,114,212,77,184,50,27,224,128,65,46,93,142,221,220,112,194,11,45,169,2,
210,114,209,26,211,123,236,83,85,245,44,94,48,160,76,11,124,32,157,109,198,137,148,179,
181,146,174,139,125,61,97,87,184,237,225,200,69,142,100,231,244,30,201,247,246,90,57,103,
60,183,127,43,196,205,142,246,98,141,52,246,98,145,151,180,85,103,115,92,17,111,43,4,
99,203,83,152,27,7,51,4,6,220,206,53,93,141,179,204,231,69,45,183,83,112,122,154,
192,81,87,42,226,208,75,72,231,246,166,183,138,79,153,189,24,249,98,219,212,145,185,221,
31,152,4,227,103,215,164,29,30,114,182,115,6,128,200,138,162,191,37,158,182,19,96,165,
26,148,16,235,125,165,203,76,182,18,0,153,134,150,92,32,139,160,249,184,159,78,239,187,
18,242,209,237,71,250,145,220,9,131,119,221,2,112,38,140,153,244,7,92,46,49,240,132,
235,242,207,216,28,136,170,26,11,159,158,196,121,83,3,211,125,183,35,0,227,209,19,91,
106,150,52,218,197,216,152,15,57,157,154,117,16,253,43,138,138,246,155,211,213,143,138,100,
78,160,238,158,90,193,149,160,95,81,173,106,108,20,173,17,27,28,207,9,61,46,33,36,
217,197,107,54,74,5,85,139,127,161,186,236,240,193,207,204,219,166,70,112,188,248,79,61,
156,83,196,90,197,145,187,17,200,27,28,75,210,217,117,113,91,80,235,39,217,225,167,92,
192,209,67,137,155,212,80,212,189,43,222,253,225,177,147,92,61,195,8,65,2,24,97,64,
184,81,205,121,179,193,97,164,238,131,32,240,70,125,26,154,169,223,101,32,16,93,201,147,
136,77,66,44,11,18,194,174,85,224,67,148,90,22,186,189,205,243,225,112,43,139,90,73,
84,128,59,29,177,210,125,232,255,77,127,57,245,82,207,219,59,225,223,239,137,180,206,219,
24,123,4,118,200,72,44,11,222,62,253,84,34,187,249,254,67,72,47,74,250,207,13,171,
129,2,32,239,162,111,16,154,200,89,190,120,6,175,132,202,141,77,244,38,251,4,23,215,
199,151,238,101,104,108,165,136,139,153,78,216,75,191,68,227,175,241,7,255,246,203,171,170,
11,181,210,189,149,45,37,89,244,163,167,68,200,33,109,92,33,243,97,20,25,220,115,106,
128,18,86,7,183,92,218,129,210,145,245,104,6,82,173,32,140,247,14,149,72,127,49,123,
199,82,178,14,19,115,45,179,166,45,184,221,115,250,136,74,112,220,160,239,8,150,60,172,
171,107,99,91,148,236,31,41,64,197,95,174,199,179,238,20,22,235,243,77,211,159,6,23,
184,3,98,129,229,246,136,204,154,202,51,169,208,154,39,59,247,214,179,72,123,6,135,59,
41,73,245,64,30,59,233,136,3,26,217,250,90,21,68,194,117,66,53,26,21,200,189,240,
57,116,182,180,154,183,24,55,224,124,183,94,214,253,237,120,83,61,47,209,198,181,98,209,
46,45,242,172,33,149,55,160,7,4,218,240,109,25,152,103,215,16,223,106,49,2,48,61,
104,106,80,141,110,52,185,95,45,190,96,211,97,108,187,134,149,251,111,160,254,182,71,95,
64,67,71,32,128,179,59,100,147,32,237,242,41,245,132,11,38,32,6,241,6,192,238,9,
119,59,77,38,213,42,142,255,203,205,22,149,249,253,75,127,95,151,91,76,217,213,41,177,
20,116,121,11,82,223,219,246,15,221,177,205,59,209,38,190,94,18,248,19,72,71,45,215,
164,137,181,123,173,231,250,88,193,233,192,74,115,240,23,229,49,50,115,36,6,232,4,185,
165,50,107,216,245,93,54,191,115,245,38,11,129,193,6,241,132,5,161,37,244,235,140,17,
227,115,11,123,114,170,69,95,12,243,249,211,27,63,73,164,2,206,71,119,185,203,25,54,
219,179,28,39,168,33,229,98,31,123,205,104,211,222,39,196,127,168,88,136,111,151,131,99,
246,137,250,47,228,122,2,139,3,65,1,165,132,26,1,218,184,230,159,138,30,9,35,175,
188,235,173,188,24,132,213,253,200,62,223,129,193,93,128,189,0,244,175,15,254,71,210,198,
189,158,41,231,22,72,239,4,3,181,184,152,205,116,252,184,160,19,70,55,237,19,248,228,
128,75,152,77,3,63,142,225,14,252,157,233,45,255,171,42,171,64,13,107,87,145,132,26,
73,71,137,32,110,178,174,185,242,129,45,211,118,11,35,113,6,241,106,191,40,250,104,139,
191,184,110,32,166,239,138,184,28,196,196,241,47,217,77,127,160,112,143,139,4,145,194,226,
200,58,84,156,32,87,247,43,28,221,36,133,96,165,82,196,109,176,21,143,165,231,32,78,
110,42,57,205,156,86,36,181,28,163,104,219,96,100,148,192,209,172,161,153,117,242,18,90,
63,225,59,28,22,116,69,160,29,192,137,239,43,251,13,146,103,234,127,236,161,46,180,36,
122,22,226,173,212,174,58,54,22,8,13,3,231,180,167,73,98,231,145,73,46,100,245,254,
159,125,24,204,61,207,146,87,246,82,190,243,211,12,211,148,153,27,18,241,77,216,126,0,
120,46,87,214,20,80,33,42,167,0,172,215,23,217,224,9,117,40,74,139,157,245,101,59,
200,133,13,131,49,212,57,30,21,55,68,71,27,100,115,83,17,251,28,215,235,167,104,51,
75,239,134,90,169,232,77,60,156,104,2,36,8,124,238,169,227,236,158,22,154,108,21,112,
246,208,39,28,56,189,23,173,33,106,165,65,189,246,105,201,150,64,79,101,68,82,149,177,
61,0,228,111,9,65,76,91,175,121,42,42,197,169,101,245,182,95,143,218,73,221,68,78,
190,104,156,172,23,50,243,202,238,189,167,71,108,51,179,45,20,202,230,34,224,88,204,14,
188,38,126,179,236,0,186,1,217,93,10,95,2,114,155,78,157,77,88,106,137,182,113,207,
104,148,150,242,190,93,233,59,95,153,147,169,252,176,22,114,117,236,212,198,239,43,144,204,
105,173,107,78,208,200,47,251,59,25,186,57,57,37,15,61,114,38,103,70,206,130,248,151,
227,246,245,64,230,147,181,80,88,217,193,40,156,144,88,234,245,125,179,32,62,3,47,30,
2,198,179,122,4,11,9,253,162,7,232,77,163,229,31,223,12,183,96,199,105,42,186,254,
3,20,134,130,14,206,75,45,9,2,141,90,11,133,106,193,87,231,178,121,82,97,141,0,
12,159,144,96,242,127,249,70,176,180,4,222,75,57,82,202,1,123,90,67,134,171,145,51,
43,227,167,163,105,78,121,111,223,166,60,197,147,30,60,127,130,32,44,175,118,79,179,202,
141,197,141,232,208,237,42,101,93,15,49,186,81,240,137,231,88,129,62,69,39,140,15,200,
227,14,172,239,253,192,134,198,65,252,140,28,150,16,183,248,8,47,237,125,127,164,76,146,
192,18,206,221,241,45,106,147,117,90,3,37,110,165,227,94,126,174,255,162,212,18,94,226,
234,202,194,88,128,200,206,82,147,218,205,81,147,156,50,106,126,148,118,236,38,212,149,216,
214,24,84,98,206,224,67,153,127,129,17,95,184,68,217,185,98,213,69,115,255,200,50,240,
37,144,186,179,141,216,49,18,133,254,24,157,120,126,24,18,243,231,71,13,138,58,236,43,
224,237,99,144,36,91,182,48,223,32,149,153,125,36,243,90,85,117,166,176,160,141,206,154,
134,118,229,238,177,160,135,18,114,57,219,143,215,224,172,226,48,114,233,195,238,149,164,236,
138,209,119,109,73,203,192,231,223,239,248,2,163,36,47,55,123,74,161,188,177,117,143,88,
230,15,190,32,129,81,3,198,44,126,84,67,247,236,138,38,52,60,109,80,94,168,81,146,
47,150,205,207,37,85,94,156,95,175,65,21,219,139,228,66,203,25,12,34,221,56,107,103,
3,209,56,88,255,82,49,185,123,226,246,126,65,7,212,231,96,188,123,95,141,2,220,50,
177,131,24,100,57,47,57,58,190,135,198,192,90,76,41,51,0,217,206,187,85,190,218,101,
120,20,95,220,203,206,208,54,130,90,28,97,226,218,17,52,122,129,63,103,134,59,131,166,
12,52,190,28,103,165,20,189,171,27,25,170,73,27,24,55,238,238,222,111,201,202,86,111,
25,66,114,126,193,245,142,86,8,224,205,215,120,193,9,98,225,21,191,10,74,253,50,178,
115,37,171,101,110,154,184,4,58,159,110,92,209,150,153,34,120,9,103,189,184,142,86,34,
77,231,70,195,71,164,97,14,253,230,229,125,88,186,249,101,44,248,192,139,105,9,139,68,
22,149,84,32,215,104,59,240,152,55,139,178,132,99,211,224,223,249,220,214,184,86,230,23,
209,26,225,248,57,34,166,33,59,68,185,140,101,162,170,73,133,228,118,53,47,255,120,189,
81,156,171,139,3,173,101,32,162,23,228,121,57,204,169,136,196,14,72,22,71,100,134,59,
5,143,182,18,203,233,180,212,11,0,218,171,95,213,124,244,254,113,38,176,139,86,110,187,
126,84,162,0,25,83,230,252,162,185,45,83,180,169,196,179,227,194,149,243,0,149,42,170,
245,248,209,51,139,192,48,103,224,200,97,166,133,164,163,104,96,231,181,120,145,72,223,147,
63,237,24,235,200,145,228,36,71,1,195,87,94,120,52,152,190,30,120,60,114,254,176,224,
39,128,170,104,242,23,64,93,6,252,218,216,248,96,232,158,76,251,150,238,16,209,228,224,
18,146,87,82,27,169,74,19,158,69,25,45,8,246,124,143,157,8,194,103,191,115,220,24,
91,177,24,102,82,99,251,79,102,149,223,90,72,84,245,243,21,83,105,130,255,45,41,14,
75,119,65,240,65,74,201,71,146,136,177,59,84,47,155,63,36,179,7,119,108,61,166,227,
161,81,151,224,159,97,222,161,5,135,195,62,234,22,110,195,76,197,131,249,218,215,231,63,
24,141,73,187,152,84,122,179,115,13,221,150,214,188,215,26,139,191,185,105,222,218,222,40,
162,206,186,61,65,226,220,19,174,164,178,55,80,135,203,44,167,228,204,164,172,201,1,162,
143,180,242,16,138,209,111,61,170,70,12,35,203,120,236,74,96,62,55,234,193,188,101,141,
71,60,28,254,121,254,125,185,19,137,98,29,118,52,83,228,224,203,189,163,183,34,10,83,
164,181,132,213,154,230,72,219,101,103,210,246,135,209,43,87,93,153,143,20,199,94,14,159,
66,25,137,204,210,231,91,3,121,100,198,150,114,107,158,124,153,154,38,17,103,57,167,250,
141,204,252,147,68,172,100,59,120,10,203,254,57,213,219,29,140,216,86,132,17,225,60,156,
52,58,109,180,178,231,221,132,25,82,187,157,54,204,184,246,223,9,70,169,209,88,139,23,
104,252,49,132,61,24,224,224,190,64,210,67,96,3,32,125,98,250,248,152,165,11,111,34,
89,140,108,153,187,148,201,208,116,201,252,250,150,5,232,192,0,1,251,147,239,103,244,241,
218,216,73,94,103,9,38,33,45,48,145,186,152,8,18,213,88,248,242,168,56,184,177,156,
6,206,196,38,120,178,159,207,117,222,164,134,110,121,124,111,116,19,0,151,47,147,113,53,
86,107,139,174,124,184,37,182,162,216,171,77,54,37,224,67,166,135,232,129,75,241,1,95,
133,215,111,79,154,97,15,161,18,223,96,93,110,39,26,153,120,35,176,152,140,79,167,70,
12,214,74,129,74,74,144,108,17,115,190,229,223,157,63,175,53,234,38,212,99,178,137,240,
69,64,187,90,233,74,236,200,245,209,204,196,235,176,23,181,42,223,14,178,241,120,124,159,
26,219,154,94,204,50,14,109,143,247,82,246,190,182,35,195,199,2,29,117,255,200,111,148,
60,45,72,187,8,123,22,151,133,13,159,53,231,137,87,100,50,158,0,229,255,209,6,236,
253,72,136,233,153,72,27,63,106,67,16,148,189,199,59,223,124,96,53,222,101,169,221,102,
39,59,117,8,241,156,138,203,214,4,219,225,117,189,116,141,167,51,34,164,239,142,27,197,
212,0,155,119,162,255,180,220,35,70,1,245,81,227,19,124,189,95,8,145,247,128,8,102,
101,179,193,162,128,217,180,148,28,133,116,43,58,214,121,186,89,24,98,23,215,78,245,162,
91,236,133,144,86,114,6,130,130,251,54,130,183,197,125,145,114,2,104,246,27,203,150,79,
240,12,227,33,137,157,109,72,89,44,118,92,32,229,112,37,152,187,86,178,78,50,219,173,
50,161,114,179,192,62,55,71,8,218,77,134,62,185,94,156,175,47,200,63,28,251,69,234,
224,54,147,50,65,119,184,50,156,175,115,55,81,197,253,199,226,200,255,213,19,132,137,64,
67,233,188,42,92,135,156,85,86,222,83,213,233,95,199,138,176,251,84,0,21,55,43,101,
88,19,18,164,71,59,40,103,192,115,120,208,23,138,6,100,93,76,217,29,23,125,227,43,
176,36,61,19,94,80,218,60,85,192,177,195,200,132,113,174,134,126,151,117,151,200,243,57,
34,88,96,134,79,77,243,200,219,230,18,36,133,136,253,213,198,64,238,209,53,223,2,153,
93,242,191,46,206,131,197,12,164,3,228,244,197,193,169,182,80,201,118,216,13,233,31,125,
58,94,24,202,249,171,78,115,83,170,251,175,243,43,76,112,222,252,105,87,145,162,143,114,
164,163,175,154,110,188,65,249,230,200,2,55,51,32,243,173,171,174,83,124,167,226,7,79,
18,249,218,0,7,205,169,242,4,207,128,92,193,181,27,153,159,226,138,98,251,124,30,2,
214,25,254,4,149,220,218,85,206,241,162,102,190,41,97,206,54,230,97,97,206,90,51,29,
100,121,251,76,235,64,146,123,170,22,224,129,209,217,248,28,43,162,104,2,192,83,135,31,
203,245,22,6,88,185,79,57,17,242,67,32,185,242,83,27,167,180,249,38,69,196,139,76,
97,3,193,147,188,255,11,71,247,125,96,71,142,220,200,127,50,148,211,55,17,157,43,38,
73,107,190,71,12,6,239,57,243,117,98,4,28,203,164,168,209,8,176,177,28,10,43,233,
228,108,2,102,166,100,153,94,227,16,171,27,224,45,48,125,209,0,169,124,249,34,223,243,
126,128,190,88,153,132,14,44,30,194,242,98,118,15,169,103,131,235,100,195,58,106,216,106,
88,17,22,78,98,211,196,203,253,160,169,46,74,126,150,233,187,107,185,40,234,8,15,93,
35,184,235,14,159,44,84,70,12,121,140,94,183,68,7,107,98,214,144,71,81,49,167,119,
27,233,183,144,80,127,105,238,224,195,203,202,78,29,131,4,67,149,179,47,32,139,88,101,
38,3,28,24,109,0,35,14,92,122,249,10,158,130,131,94,184,187,3,55,38,114,181,67,
27,143,43,164,39,215,39,75,21,59,56,248,68,251,48,121,241,59,164,53,104,112,230,118,
2,51,199,146,151,49,249,9,152,168,128,76,14,165,243,119,29,179,91,247,249,198,52,194,
111,205,229,17,100,151,44,130,140,156,208,192,13,32,198,141,223,21,76,1,113,194,61,125,
165,16,4,162,10,181,33,58,69,3,97,45,36,40,189,44,140,198,193,13,210,165,88,218,
113,22,14,41,90,122,224,96,168,30,199,122,252,77,179,104,28,37,24,70,177,77,46,74,
126,163,67,104,239,11,112,236,111,236,122,118,13,73,202,38,142,177,7,149,131,62,109,194,
241,210,63,230,22,171,118,234,90,124,235,65,54,39,213,62,201,40,92,207,115,41,99,65,
206,91,44,17,98,80,146,50,240,88,101,81,221,41,106,150,156,155,201,201,200,1,253,168,
139,177,22,82,117,151,127,139,107,67,46,234,164,33,106,78,140,227,203,194,183,139,26,58,
68,171,124,11,176,117,87,75,20,199,101,138,233,71,35,75,237,17,57,229,44,174,197,174,
56,200,14,168,167,85,210,125,40,152,236,219,156,27,105,167,118,125,255,72,116,141,189,149,
167,155,51,254,148,239,75,191,120,34,150,96,107,31,98,113,105,173,80,250,175,174,251,53,
162,225,32,185,75,11,20,169,92,111,164,246,33,88,225,165,121,178,0,118,118,18,46,8,
173,13,160,196,145,156,49,45,118,107,230,44,53,194,150,122,170,116,168,145,249,185,232,238,
30,151,61,215,13,50,65,52,221,172,72,85,189,156,230,140,33,9,166,144,211,143,144,188,
151,189,107,166,64,23,67,14,212,88,18,211,92,68,74,146,84,251,19,59,69,136,128,48,
110,4,61,183,6,158,218,197,50,10,238,127,242,211,248,140,147,15,192,208,94,228,236,41,
16,116,17,110,0,245,208,52,18,123,83,232,219,57,241,57,76,81,24,43,249,32,83,126,
85,33,64,251,162,39,76,36,113,19,26,88,133,135,2,1,45,247,37,43,243,152,145,168,
22,243,64,41,181,198,99,202,106,171,85,54,248,20,78,132,6,133,246,67,156,166,131,178,
186,164,31,249,247,42,206,175,51,130,172,108,152,58,178,97,218,164,235,159,188,29,105,213,
222,20,58,102,44,44,200,60,198,1,90,124,12,96,148,231,193,119,18,204,157,35,251,188,
106,32,242,213,110,139,194,112,48,160,96,43,148,24,120,88,69,200,88,71,33,47,75,98,
212,158,137,101,89,249,237,41,18,78,13,171,242,25,200,92,61,136,144,37,164,168,198,29,
105,162,193,93,101,101,49,156,30,14,33,61,216,82,151,176,68,15,116,11,191,51,240,102,
217,152,196,143,31,55,38,125,14,4,200,163,137,187,80,248,207,182,4,63,189,29,220,38,
88,131,236,242,240,127,109,245,234,166,63,17,46,242,194,212,13,92,29,58,236,197,241,154,
220,209,108,202,102,150,29,214,87,144,139,222,116,220,125,19,192,192,242,73,0,250,45,163,
214,255,49,12,64,192,199,79,249,43,121,135,118,203,148,153,171,20,139,60,235,198,178,152,
23,165,207,253,78,87,170,208,160,47,192,171,19,252,148,102,37,254,26,156,206,0,91,198,
63,213,176,170,139,229,3,233,124,3,238,193,84,39,174,144,111,122,180,55,202,93,106,172,
16,230,127,241,24,251,15,63,77,221,212,68,219,138,217,30,56,118,9,57,162,123,111,145,
199,130,219,143,109,217,175,5,171,138,141,148,127,73,141,212,202,49,160,85,52,205,36,163,
42,44,170,136,70,82,51,83,220,216,189,40,230,2,137,209,207,78,0,115,239,225,145,191,
179,31,162,223,171,206,148,142,92,32,33,10,82,150,103,236,115,81,232,108,84,69,253,184,
188,243,63,165,29,61,12,152,101,10,7,165,24,143,208,205,106,69,130,41,43,252,187,245,
90,185,20,18,140,131,248,203,195,199,228,26,27,96,201,145,120,142,188,153,90,75,212,218,
118,75,15,229,94,231,115,24,81,91,218,35,187,157,140,231,143,155,210,197,195,255,208,255,
197,167,21,96,183,226,181,236,42,114,177,58,165,139,248,186,121,155,19,151,254,102,168,111,
51,52,28,211,190,54,164,117,16,152,103,92,90,153,45,107,228,209,28,156,0,19,36,20,
60,206,53,177,59,190,107,115,112,164,190,25,26,72,137,3,220,177,37,16,139,188,180,115,
159,37,67,176,81,88,174,2,156,81,37,172,93,196,67,180,215,191,35,226,97,76,165,123,
1,147,251,28,196,10,86,126,191,81,217,93,251,88,157,220,13,132,240,45,221,89,186,168,
190,149,239,188,72,4,174,44,57,96,68,241,178,60,15,89,160,57,136,67,16,228,8,89,
249,171,166,35,78,197,5,45,97,137,25,159,237,198,110,157,146,28,145,75,192,102,139,248,
150,153,119,108,246,114,157,0,207,126,111,127,90,52,1,149,156,251,53,103,69,6,104,60,
171,219,129,199,160,192,21,105,124,208,18,119,187,169,170,176,237,94,70,97,88,113,103,177,
64,21,47,251,196,51,190,236,77,77,27,253,192,37,89,164,192,200,206,78,198,81,252,13,
153,197,112,66,94,199,235,200,44,170,253,152,128,155,137,92,150,71,232,48,55,183,206,120,
132,11,159,19,244,217,205,138,239,248,20,193,139,10,254,111,82,137,231,14,164,197,39,1,
47,30,167,135,122,155,56,113,81,219,131,76,29,113,11,254,218,133,155,63,120,142,57,130,
79,100,246,183,165,166,39,137,246,142,20,123,130,139,179,86,131,90,46,44,252,131,34,142,
196,99,150,166,81,219,178,206,57,21,17,76,97,213,167,74,67,90,11,114,44,129,167,150,
32,92,210,100,64,100,17,194,133,3,127,97,20,5,104,164,162,53,23,108,81,237,20,254,
194,25,13,190,205,128,185,167,145,232,160,127,212,83,186,122,177,43,140,142,91,131,25,203,
35,93,186,157,90,157,8,255,224,7,99,245,250,149,6,93,217,228,214,143,58,18,210,237,
138,166,244,53,122,168,239,78,138,213,30,212,211,71,100,248,184,112,224,154,46,48,183,26,
84,186,133,184,232,26,69,227,120,1,45,169,57,200,121,196,199,187,12,134,74,47,225,224,
60,244,145,40,92,37,241,53,131,182,214,133,5,200,32,76,213,86,43,137,137,118,180,160,
51,180,131,173,119,244,112,23,106,98,77,12,135,219,154,39,15,7,236,46,254,158,51,208,
216,22,203,220,229,208,112,190,53,237,146,11,124,118,133,174,50,222,35,6,167,220,184,44,
196,7,58,229,220,212,202,153,97,88,162,250,225,37,158,84,86,254,232,82,140,234,181,104,
235,193,95,178,245,137,171,254,38,214,223,103,227,144,48,25,237,18,221,32,219,129,154,49,
6,205,56,105,73,169,204,220,131,172,159,65,170,23,65,179,66,195,46,17,21,166,178,245,
97,50,150,166,35,48,30,232,46,157,87,150,166,26,92,207,101,192,80,239,11,52,5,149,
162,226,147,132,219,6,161,22,152,6,210,2,175,147,100,25,75,4,204,135,58,195,55,251,
178,223,151,32,235,215,95,242,114,250,253,27,175,167,125,8,254,66,59,154,148,132,239,147,
247,119,249,22,92,8,60,197,152,202,202,213,149,57,43,164,161,121,230,92,251,129,186,61,
240,109,130,168,250,8,56,129,136,237,22,39,223,163,197,6,189,160,86,116,143,134,87,25,
28,84,134,10,73,199,133,84,101,188,233,11,240,170,132,212,14,38,91,228,186,9,122,70,
90,66,0,58,247,62,204,211,58,43,49,245,54,166,184,155,30,217,215,163,165,141,108,1,
50,184,199,194,1,160,205,18,167,62,13,49,216,28,22,154,220,111,113,69,128,167,68,153,
243,100,127,95,194,192,19,116,77,107,64,62,226,3,194,96,218,245,192,79,56,197,58,186,
131,2,23,101,54,62,137,164,80,130,114,83,103,187,186,78,138,160,152,173,88,199,204,122,
26,42,109,36,73,155,97,202,214,179,202,153,57,68,19,147,1,78,133,226,217,184,123,154,
166,21,136,8,75,143,97,254,164,30,110,97,110,142,183,140,56,70,62,159,183,30,120,165,
206,164,44,229,207,19,127,70,28,222,4,60,215,147,30,200,47,23,122,198,219,1,138,107,
113,60,90,128,105,21,207,108,4,126,130,74,176,165,248,129,169,251,42,46,104,132,126,90,
120,127,221,221,13,16,198,246,12,208,132,204,79,221,91,38,225,110,32,192,246,95,190,171,
161,181,188,171,80,238,70,77,223,86,139,200,251,68,248,95,56,228,166,159,71,159,49,40,
139,88,138,0,6,7,223,154,246,192,153,152,141,120,245,145,11,186,211,185,77,150,163,63,
20,192,89,250,202,27,190,28,198,132,49,168,94,218,0,57,77,209,95,67,40,46,229,148,
238,179,25,135,33,8,254,22,74,113,189,165,12,231,79,12,7,96,126,136,41,174,172,136,
33,219,47,232,88,5,11,4,31,35,63,32,195,104,180,202,89,103,230,137,84,130,48,1,
235,212,70,26,0,149,78,226,145,149,20,208,15,5,240,73,35,109,216,86,215,12,212,203,
81,224,202,37,156,203,61,88,6,166,64,74,21,71,104,18,182,165,43,193,66,78,152,64,
74,134,82,65,228,4,245,222,22,67,194,8,104,202,245,189,102,227,37,38,137,164,50,253,
224,211,175,212,108,117,94,31,187,158,63,93,158,55,224,56,80,138,70,11,255,17,184,34,
255,2,85,6,242,181,45,65,68,192,184,102,125,43,120,169,130,249,108,0,250,191,217,21,
8,202,229,226,235,227,108,238,112,118,242,151,161,192,117,120,129,254,7,38,185,129,190,184,
33,67,76,42,120,200,22,68,188,209,100,45,175,187,209,50,46,255,58,6,195,108,198,7,
235,85,172,186,108,239,163,43,100,74,153,153,170,38,112,54,90,0,40,184,245,138,103,12,
58,115,58,14,55,110,170,211,182,82,175,132,238,103,227,4,79,26,132,170,86,26,90,6,
122,217,156,123,39,47,48,213,216,26,66,195,131,24,55,253,172,86,11,167,76,192,52,217,
163,159,152,25,197,10,127,62,249,99,248,73,228,70,174,88,249,26,80,186,147,196,130,243,
155,71,134,159,175,252,202,203,182,206,246,166,32,238,104,46,215,82,214,91,210,49,39,174,
70,135,200,220,16,74,133,138,160,79,46,150,93,57,32,4,20,52,235,246,45,67,251,75,
190,146,166,254,255,165,29,56,245,116,86,166,51,129,47,42,55,85,243,92,112,29,36,191,
69,157,64,83,81,138,43,101,99,144,44,206,5,65,25,244,124,241,111,230,60,242,245,227,
250,214,70,188,214,194,150,137,132,198,53,232,233,30,179,165,66,240,213,128,24,13,193,98,
201,3,29,13,140,138,99,224,80,78,135,161,36,90,252,12,227,214,178,12,154,165,202,177,
12,32,156,210,74,219,222,17,29,185,225,119,144,66,60,79,157,230,109,107,141,79,109,87,
141,237,75,71,24,49,145,180,214,14,237,81,105,52,211,45,30,66,15,175,240,95,53,83,
31,28,48,53,179,170,48,34,223,197,131,35,232,233,211,197,129,5,148,197,35,86,61,38,
169,245,49,7,238,181,165,122,29,223,172,230,123,115,117,160,18,35,231,226,253,210,242,73,
235,50,10,176,127,71,15,81,93,59,61,40,72,133,128,34,81,214,255,157,208,239,109,107,
61,154,17,18,170,203,28,146,149,51,195,187,40,187,226,159,195,4,38,57,12,39,232,145,
47,143,213,205,23,13,105,121,157,229,179,70,67,27,91,20,183,196,126,122,136,183,64,86,
0,23,46,162,116,227,104,104,99,159,144,118,75,36,46,74,169,215,31,12,74,205,115,242,
252,193,65,48,53,51,234,132,91,218,134,195,200,254,183,125,33,46,129,203,45,238,195,118,
53,48,33,6,16,84,142,92,248,64,50,9,143,68,147,187,237,78,179,25,41,162,135,50,
83,111,48,215,6,176,184,152,18,233,183,122,83,144,68,57,243,108,145,40,164,254,67,98,
94,90,231,215,220,229,224,113,76,185,43,192,155,177,233,88,4,250,244,4,33,125,188,135,
189,106,99,62,239,185,51,151,113,196,167,74,248,166,234,52,183,179,231,144,17,81,68,133,
238,137,146,187,55,26,121,156,132,47,73,40,50,113,220,10,126,56,84,63,190,254,15,75,
143,153,59,192,91,18,119,130,12,171,105,173,108,92,111,164,98,103,55,226,20,153,160,101,
223,67,127,159,60,249,116,241,247,76,213,126,157,171,184,114,191,161,36,10,172,229,125,48,
18,25,126,245,69,82,224,109,73,224,201,126,204,43,253,165,106,219,62,172,208,121,183,138,
167,216,129,103,244,162,38,118,68,52,34,245,23,157,146,122,77,105,198,107,238,197,112,45,
108,50,231,152,169,45,127,166,148,0,23,168,158,226,45,53,132,59,198,49,127,33,201,19,
127,75,148,20,36,91,42,187,64,95,148,174,123,149,65,15,160,175,167,236,89,226,28,70,
255,129,88,218,86,188,173,110,61,141,159,112,219,67,252,87,57,58,149,213,77,184,141,242,
185,158,211,27,57,141,98,162,201,124,119,213,76,80,20,95,138,232,118,100,206,153,91,194,
104,25,87,164,178,71,168,247,62,177,141,131,207,149,192,238,162,134,80,187,94,4,153,221,
6,220,20,131,49,252,78,237,95,115,0,90,223,66,123,115,139,131,247,174,43,153,154,106,
178,71,122,22,65,201,32,214,7,165,184,34,56,81,50,195,31,59,29,183,15,36,111,145,
20,228,69,161,76,41,131,88,6,79,207,125,80,168,142,17,207,153,197,233,179,6,121,165,
219,12,138,241,54,146,225,50,234,118,107,69,27,93,30,164,10,209,8,165,134,83,186,54,
100,126,140,58,225,67,116,22,159,144,3,63,34,202,24,174,118,100,89,118,202,147,252,57,
89,193,36,77,165,140,139,114,170,219,1,163,166,44,115,194,132,10,43,23,217,164,204,62,
218,18,141,71,140,226,146,244,110,138,133,236,245,125,230,229,75,244,129,17,15,241,132,244,
164,65,67,228,164,152,191,219,168,40,180,247,127,48,219,60,183,125,109,77,110,206,94,69,
136,92,79,124,182,55,123,127,193,127,43,172,25,202,132,170,2,133,48,233,59,198,39,204,
165,91,12,60,34,61,33,189,161,22,127,95,177,111,178,95,23,138,46,220,51,230,237,6,
56,211,181,144,32,109,182,138,81,199,0,77,7,108,50,40,2,60,30,242,93,158,28,219,
154,180,4,18,16,197,170,30,255,169,222,135,155,48,5,88,26,3,176,194,248,129,40,82,
86,237,32,172,20,247,104,85,176,220,131,223,229,44,94,233,168,83,215,112,226,174,138,241,
96,133,210,114,226,151,152,161,249,83,148,122,198,219,124,53,21,12,147,59,36,45,35,224,
130,200,190,234,238,51,164,153,223,122,50,36,53,224,220,167,25,248,173,2,203,185,155,23,
239,130,30,77,52,94,181,130,118,195,50,65,107,116,214,76,170,108,5,249,41,169,23,10,
68,78,150,12,14,66,117,189,147,243,156,203,145,52,190,25,81,228,227,53,153,3,148,58,
209,32,9,72,235,123,158,128,176,93,96,132,116,148,241,125,86,35,45,40,200,28,203,129,
84,44,131,34,6,19,239,228,226,207,211,130,103,68,67,218,27,78,248,36,149,201,28,126,
116,9,170,176,184,162,115,70,2,51,239,187,221,44,212,125,117,26,130,166,108,33,176,7,
213,33,6,130,201,160,97,179,74,154,199,247,227,137,208,82,42,52,225,68,220,136,162,199,
118,148,77,138,220,158,123,40,193,143,146,109,60,91,11,107,17,98,4,63,153,202,241,20,
89,87,42,161,15,150,160,129,250,204,119,76,207,64,68,31,127,136,36,73,64,1,111,114,
44,164,96,25,76,62,140,173,26,246,12,179,68,165,152,176,176,104,141,73,108,205,225,134,
100,8,97,38,166,250,36,243,36,176,36,228,218,176,107,42,27,237,224,147,100,171,26,70,
51,40,21,76,108,56,188,76,190,183,29,116,253,55,67,240,162,177,19,152,69,33,26,80,
169,126,189,250,150,84,167,84,156,254,217,152,34,102,106,29,108,112,153,11,210,111,207,233,
208,148,169,167,133,179,237,156,144,90,148,251,234,239,104,203,15,23,164,32,56,58,39,25,
84,37,253,18,226,179,169,7,228,199,5,177,169,84,58,88,18,33,84,46,190,61,210,195,
74,166,171,22,210,0,132,10,191,142,184,175,131,80,211,199,20,159,20,32,58,255,236,33,
90,209,145,179,151,246,120,107,226,202,113,70,98,96,246,7,125,176,60,81,17,61,147,20,
190,99,249,251,119,168,79,30,94,247,111,172,40,31,14,146,54,234,163,228,128,84,58,250,
130,172,246,217,182,225,40,68,155,67,118,131,144,164,45,68,168,18,206,27,64,17,65,232,
65,60,60,16,139,81,55,28,125,116,189,109,215,247,128,33,36,152,129,147,133,97,67,236,
132,177,27,58,6,33,229,215,36,121,130,182,14,99,20,149,88,26,216,87,114,244,95,220,
3,125,75,92,77,171,195,54,86,230,241,128,215,134,215,248,126,111,45,100,184,214,144,112,
2,238,245,109,26,225,183,60,253,179,223,121,195,251,128,254,152,27,139,212,138,240,212,117,
240,23,155,34,180,128,228,22,174,164,242,1,253,222,11,2,141,191,25,157,51,125,62,22,
227,74,157,84,180,196,62,177,203,161,249,156,115,125,128,84,73,60,169,186,135,128,87,60,
24,200,140,195,145,169,191,252,97,229,15,225,240,80,4,141,24,213,201,79,148,221,212,13,
89,222,221,81,106,53,175,148,22,197,222,131,80,170,16,68,160,136,155,99,220,110,145,75,
157,224,60,169,36,150,110,165,119,181,6,128,1,139,230,109,125,162,92,230,160,39,78,226,
176,227,216,29,5,160,69,235,57,133,133,203,164,70,119,104,104,37,117,75,195,64,56,85,
41,162,129,207,36,1,125,13,202,169,154,66,153,214,7,147,11,167,109,16,79,163,47,192,
159,57,65,190,127,214,210,60,144,159,146,214,202,186,114,192,158,174,171,4,142,21,244,60,
169,96,43,46,204,34,173,218,65,186,208,112,9,120,197,115,214,97,81,249,236,9,151,64,
67,199,65,0,155,196,3,57,180,137,96,81,75,155,229,197,111,12,215,146,147,221,193,215,
189,218,139,29,83,53,212,131,246,121,229,200,115,131,189,112,189,56,145,106,251,30,180,62,
224,207,78,54,12,242,119,91,79,65,186,90,222,209,154,213,12,189,3,65,158,105,230,94,
229,130,55,105,225,111,3,58,101,3,142,52,52,60,90,163,252,234,83,239,211,45,227,166,
1,135,9,120,102,97,211,89,211,130,194,43,21,6,118,209,51,197,28,41,203,150,74,54,
93,33,99,203,197,196,1,226,134,144,106,89,27,178,57,206,40,221,162,172,98,2,165,160,
244,172,239,194,11,33,47,176,70,26,213,12,99,255,88,118,106,72,254,131,129,218,240,141,
31,132,251,56,1,199,146,12,67,45,163,50,107,21,73,137,124,40,36,110,210,55,209,229,
19,96,41,249,231,126,104,250,77,183,250,81,183,40,166,38,213,255,110,77,73,205,72,202,
35,159,158,17,223,13,66,188,27,137,48,126,55,79,99,163,124,207,68,82,175,178,200,31,
70,247,25,129,148,68,148,32,13,18,28,7,59,210,86,128,115,105,1,85,209,149,114,64,
248,28,68,219,94,134,72,248,27,152,224,234,16,47,74,144,238,154,192,5,99,128,200,25,
164,66,141,112,146,218,1,180,210,144,189,190,61,51,4,64,171,26,236,239,48,111,18,220,
116,169,107,97,188,245,211,220,162,6,127,20,36,132,44,180,202,4,103,27,17,71,151,216,
50,47,173,36,134,52,199,71,88,162,16,94,9,227,212,121,136,110,122,133,72,159,110,13,
89,65,167,114,48,188,120,77,192,93,24,87,121,176,181,38,172,126,9,139,217,52,43,102,
171,106,140,201,164,74,157,147,17,18,43,5,131,142,207,241,84,34,63,202,204,163,246,169,
104,47,141,44,60,222,140,186,74,214,173,124,103,226,0,244,158,53,52,245,151,191,153,5,
89,202,214,252,231,193,118,215,70,133,232,72,255,203,139,136,194,37,43,157,51,13,67,8,
8,96,15,187,144,201,143,193,194,6,221,199,80,4,157,118,161,9,121,33,53,122,42,119,
233,10,167,152,48,228,226,28,242,170,170,77,178,196,146,82,211,224,12,181,24,187,218,31,
28,248,10,37,154,213,250,116,164,133,66,94,51,77,4,132,5,201,245,97,49,130,114,134,
235,159,88,155,61,184,207,151,72,206,213,123,116,193,40,189,222,147,109,151,118,159,84,77,
137,62,255,146,101,22,242,46,0,58,17,33,190,134,151,153,255,206,163,210,145,181,101,174,
249,106,217,27,220,21,212,119,197,254,80,2,11,199,0,163,146,5,223,32,243,32,47,118,
32,105,95,119,19,82,135,238,137,171,121,120,137,183,19,106,96,176,34,161,232,222,63,6,
236,220,226,46,143,24,87,32,163,39,51,214,51,216,40,220,201,80,191,196,248,166,178,110,
159,157,71,235,176,51,229,240,222,34,10,143,23,96,224,2,49,76,118,39,126,250,64,229,
77,221,165,116,82,134,86,13,253,49,60,244,212,59,88,12,244,55,185,161,174,158,141,227,
201,149,224,131,188,39,133,248,7,250,85,53,106,215,85,247,67,231,235,239,82,131,81,167,
55,145,197,116,178,173,0,192,1,121,131,132,133,128,31,45,97,129,206,63,154,20,133,101,
125,226,109,163,88,181,72,232,5,60,39,254,49,169,20,12,74,77,52,76,36,85,72,0,
13,106,12,245,54,221,153,15,42,61,16,230,194,71,53,8,168,127,91,168,143,54,181,129,
215,247,124,9,79,215,61,67,166,88,110,36,126,34,206,21,99,221,33,91,92,193,75,128,
124,127,177,109,149,27,126,151,220,13,140,82,142,146,112,211,226,134,150,69,68,121,42,242,
192,84,228,61,152,66,15,54,107,100,202,170,54,7,169,123,9,1,105,0,239,158,103,183,
186,23,254,143,16,102,118,175,90,118,82,50,142,104,144,160,75,83,176,153,158,203,124,233,
169,143,166,119,122,164,176,252,75,243,62,141,30,74,69,239,125,12,180,49,208,116,120,143,
209,214,211,151,235,65,112,195,176,140,191,136,26,44,108,74,132,51,229,92,221,36,20,90,
202,84,177,170,87,75,144,8,227,171,209,199,124,207,170,87,211,111,10,165,81,129,38,34,
26,31,233,91,168,182,251,210,64,51,29,38,123,9,229,210,152,186,36,173,62,34,12,142,
11,220,68,169,149,3,198,178,52,48,195,87,148,252,227,10,40,80,136,75,169,48,80,196,
91,156,58,228,49,196,182,25,177,184,64,212,137,210,67,141,78,169,46,90,178,89,78,30,
26,80,97,16,6,104,113,186,93,27,94,86,141,124,113,249,55,42,201,40,119,191,87,188,
50,163,105,58,151,250,111,159,216,22,250,60,29,141,11,0,194,109,61,154,119,216,252,234,
10,50,253,177,208,153,200,74,131,162,192,165,243,2,37,118,191,117,44,193,0,174,28,221,
255,74,95,104,108,202,7,133,245,139,151,51,25,34,27,77,196,184,217,9,204,91,109,168,
222,232,121,120,146,63,69,45,181,194,233,241,76,84,49,249,46,51,230,19,173,238,148,196,
160,47,68,224,136,93,31,186,41,6,52,27,63,225,55,215,102,103,249,241,162,41,201,65,
183,104,102,173,14,221,151,99,104,130,123,52,117,17,246,27,22,110,176,212,172,195,234,156,
100,251,77,55,63,156,69,21,55,203,51,95,175,226,95,168,106,97,146,255,235,14,249,216,
238,74,22,94,9,53,193,60,78,104,106,103,69,50,210,152,191,233,179,22,135,234,17,226,
151,162,181,63,229,155,154,238,215,181,112,193,240,111,40,140,181,119,240,149,133,77,64,233,
181,7,153,145,88,115,15,39,176,54,251,150,1,121,139,106,14,138,160,77,64,195,170,96,
98,36,167,170,208,237,168,106,75,218,65,208,76,228,173,161,67,22,202,152,177,130,35,181,
47,119,244,31,177,30,161,137,2,8,229,22,226,79,168,109,141,132,64,90,101,37,46,64,
228,175,186,191,211,138,5,136,86,27,101,244,31,102,27,45,97,94,118,164,235,3,101,142,
96,157,146,72,131,102,224,44,80,102,185,153,143,141,9,87,87,20,17,108,79,14,155,2,
104,1,84,72,243,149,152,213,10,87,23,25,135,228,30,245,17,254,58,182,218,177,85,71,
245,128,85,104,136,95,147,201,220,228,73,159,107,170,232,154,155,134,9,141,54,177,153,233,
86,73,163,73,12,116,124,136,83,29,77,234,230,132,118,246,62,164,183,117,60,63,84,160,
129,170,13,176,116,178,207,175,159,80,252,145,94,55,77,133,243,163,192,137,242,30,203,217,
175,182,0,119,163,172,228,154,78,33,14,194,232,65,225,42,0,147,83,139,138,23,90,142,
189,20,76,50,188,185,143,21,227,15,100,86,80,243,178,219,44,21,144,58,152,63,208,146,
212,106,225,98,141,28,79,41,171,245,114,157,204,42,100,42,177,234,162,139,37,7,230,37,
87,149,232,175,114,169,54,150,228,93,77,239,28,57,140,197,166,146,174,186,226,92,156,138,
30,28,36,129,49,22,235,10,142,212,170,237,173,92,87,175,142,235,71,28,78,67,214,61,
167,110,187,68,12,62,155,228,172,103,96,121,18,79,213,195,153,35,154,45,95,133,174,126,
237,160,251,165,29,2,73,193,154,196,211,242,128,62,40,251,150,102,27,174,137,199,178,62,
182,41,221,166,207,45,71,196,187,158,46,61,206,235,52,214,186,72,127,86,173,43,178,182,
75,147,83,209,238,149,21,93,13,86,77,146,131,193,135,162,46,251,61,94,186,189,237,111,
240,136,38,26,70,29,7,3,7,36,152,12,191,119,187,199,212,82,168,176,228,175,94,54,
51,234,110,209,60,180,158,67,107,130,160,96,194,109,30,110,181,69,162,1,164,184,52,252,
171,36,64,71,83,196,12,107,120,237,236,124,83,192,54,175,7,212,206,88,164,74,102,87,
64,17,80,108,128,26,76,40,201,46,6,18,187,220,48,148,124,134,193,242,73,214,105,68,
44,194,140,135,212,175,72,53,94,228,32,174,109,231,76,150,89,127,221,28,223,206,143,246,
58,250,193,21,136,177,214,183,193,128,234,52,57,124,92,226,230,128,13,191,77,190,91,224,
43,64,103,46,172,248,23,191,223,15,196,133,213,95,138,199,137,253,252,67,232,215,25,59,
109,37,209,2,209,85,198,213,185,50,176,62,84,100,57,224,197,3,58,52,66,235,180,72,
79,9,136,81,39,19,231,32,121,233,221,203,149,38,116,226,77,118,86,102,119,49,96,77,
149,214,70,134,83,204,251,211,132,194,161,243,128,190,225,7,196,87,156,126,171,85,148,36,
195,248,102,14,255,223,127,28,58,68,201,34,253,245,170,167,189,109,211,216,78,179,158,80,
242,54,247,46,5,125,144,2,236,84,193,202,101,122,124,1,1,217,21,167,160,62,218,10,
193,252,115,230,240,158,105,193,232,47,204,196,133,231,145,10,56,158,72,67,171,13,217,201,
167,13,209,227,28,9,75,182,171,16,107,6,73,181,77,204,41,115,103,42,215,124,211,125,
155,181,140,253,157,7,34,74,6,105,137,35,252,105,127,20,192,3,90,102,32,197,110,115,
247,17,139,106,147,84,195,43,99,55,165,207,98,142,57,215,27,137,252,207,178,185,8,99,
5,196,146,55,216,12,6,66,247,128,40,56,93,47,146,189,15,81,119,249,240,62,226,227,
89,65,244,193,250,246,12,15,111,192,239,40,170,120,143,65,162,156,54,46,108,228,38,239,
18,122,21,163,83,83,46,31,114,50,123,60,99,111,139,171,176,248,215,43,41,38,21,152,
236,24,36,120,7,124,248,23,98,63,124,106,131,61,124,142,14,132,156,240,167,14,122,252,
245,247,67,120,218,6,189,104,60,212,229,88,32,89,62,107,110,215,52,132,28,93,195,111,
237,226,196,151,211,251,86,65,86,36,46,172,60,78,164,225,37,228,214,76,57,81,94,4,
229,52,248,96,30,180,198,49,176,194,35,22,52,200,219,57,197,16,55,161,168,106,94,219,
142,200,76,10,167,166,155,103,181,111,76,53,105,20,71,29,27,109,141,118,113,171,68,143,
122,237,186,241,226,210,75,180,249,185,134,212,215,213,250,12,249,243,21,22,124,245,69,118,
64,24,196,117,233,60,167,175,123,69,145,71,254,169,168,46,40,119,181,135,41,149,77,80,
18,116,80,37,126,143,124,206,60,10,34,34,0,160,148,219,9,139,90,180,61,217,242,50,
95,27,22,12,246,204,248,154,238,27,206,157,23,18,95,252,174,219,251,132,193,210,237,24,
134,152,1,193,32,171,171,213,144,17,67,122,65,198,244,84,191,24,80,157,104,146,186,55,
67,38,222,185,243,225,30,80,247,242,203,196,7,14,158,249,230,178,56,123,106,118,52,232,
179,73,251,56,121,170,143,225,82,148,218,159,174,158,202,211,182,8,145,110,203,174,114,247,
224,248,191,214,209,0,163,156,243,233,74,192,204,0,220,36,79,98,119,111,25,70,153,193,
33,164,197,42,62,207,173,5,178,67,26,15,231,125,78,30,238,216,139,66,98,113,10,111,
106,148,16,73,119,167,189,228,128,215,231,118,233,93,61,144,54,50,71,175,179,5,88,231,
43,228,232,177,146,100,208,234,240,80,43,247,184,86,183,237,226,190,14,172,224,2,50,141,
4,246,47,81,10,246,14,165,107,89,28,76,57,61,170,24,79,65,221,255,20,162,179,45,
145,18,163,93,104,54,107,253,253,51,158,149,226,24,152,206,245,246,248,218,185,117,2,165,
254,72,61,174,32,27,138,94,151,186,54,4,62,206,18,192,181,146,58,62,61,198,31,67,
249,41,10,246,49,148,118,162,215,23,224,11,60,217,198,22,217,47,6,64,201,104,156,94,
247,113,58,74,147,9,161,59,50,18,233,245,249,81,114,42,94,133,223,13,234,190,22,63,
183,255,50,214,153,229,85,224,8,131,40,241,250,231,143,126,247,2,34,218,56,242,218,31,
148,89,0,229,26,158,103,79,131,232,226,73,166,212,182,242,64,152,240,3,226,188,49,0,
148,134,35,102,227,80,209,144,163,198,214,186,149,46,15,180,220,232,130,104,30,99,126,90,
102,76,57,191,90,245,1,195,13,234,40,238,91,247,234,193,229,36,28,231,200,202,135,224,
228,94,239,107,253,46,35,125,53,108,208,25,223,117,152,58,85,245,7,146,48,198,103,62,
105,255,16,190,35,113,60,125,167,180,184,215,150,213,186,245,183,194,133,162,36,40,46,235,
238,149,156,56,249,174,195,189,12,230,255,228,171,216,166,57,251,157,120,35,71,198,205,116,
9,128,253,112,87,139,55,72,88,105,218,35,29,92,232,117,237,214,214,19,56,52,22,142,
71,65,183,124,6,27,29,125,216,194,100,133,227,223,68,169,147,178,54,205,254,32,233,209,
83,2,199,73,104,253,20,247,141,10,69,141,170,177,48,8,251,82,154,220,244,168,141,64,
211,200,82,66,92,190,157,172,238,125,182,182,186,142,34,12,97,128,111,245,187,180,15,53,
224,152,195,189,115,153,201,58,190,171,98,79,143,151,78,111,238,91,4,212,76,196,169,35,
102,23,182,99,8,120,186,80,131,193,203,138,137,76,68,219,174,63,152,30,68,157,186,112,
120,151,55,84,176,241,114,168,128,199,116,193,215,120,226,103,198,162,175,30,33,129,111,132,
199,13,158,154,230,120,146,29,245,37,238,154,236,214,44,59,33,38,144,200,177,134,131,26,
143,49,116,131,152,213,82,224,228,66,131,150,71,2,85,148,225,237,178,180,16,86,175,206,
31,122,23,42,25,217,122,156,102,96,238,16,21,177,181,204,190,4,26,83,110,13,43,60,
204,162,177,95,245,185,228,23,184,159,251,74,143,229,234,66,225,220,215,111,68,204,75,98,
170,29,187,149,124,255,142,6,218,133,94,97,3,175,209,54,150,234,211,22,159,155,164,114,
18,95,223,230,143,58,135,99,133,163,111,219,164,80,100,193,167,83,149,40,4,126,20,17,
112,202,214,62,222,235,33,62,100,203,192,249,160,143,75,99,87,135,243,115,61,169,46,141,
239,92,0,4,178,17,18,167,230,205,84,29,138,50,219,165,152,94,4,239,49,93,113,251,
29,78,251,233,99,116,74,21,163,144,92,201,13,30,186,225,134,128,179,228,55,232,58,109,
192,92,104,93,57,79,195,159,5,87,22,230,146,27,69,2,165,184,106,85,38,46,171,27,
205,155,188,242,30,224,32,91,71,150,161,148,156,119,216,227,204,239,130,127,160,98,224,38,
96,112,20,215,240,224,93,93,96,204,156,179,196,62,175,42,113,109,28,108,92,109,39,41,
12,198,145,237,152,23,161,3,72,116,120,209,80,181,113,2,130,232,157,153,65,108,13,158,
176,79,177,60,7,104,105,98,24,209,4,187,251,222,202,70,22,98,41,56,11,25,220,254,
195,85,209,48,63,80,49,185,35,111,17,97,244,141,244,110,51,24,15,15,66,118,33,159,
133,188,252,246,61,168,112,64,66,74,157,206,181,134,237,22,217,172,155,15,121,7,244,98,
55,178,136,196,74,65,146,102,99,110,202,31,161,50,68,18,82,106,75,98,21,222,223,193,
129,59,82,164,209,176,137,50,139,127,8,221,17,97,59,71,236,58,58,195,233,233,1,162,
128,132,72,111,220,248,165,33,253,206,123,135,6,217,51,132,218,63,119,36,179,91,103,246,
221,224,151,2,159,97,154,171,98,70,108,177,10,160,233,27,216,165,234,14,211,28,77,28,
39,12,107,38,138,57,199,111,11,151,241,138,0,218,52,146,149,71,207,249,148,60,141,62,
59,169,198,249,145,85,30,207,94,65,180,157,97,140,205,129,133,166,27,230,155,119,22,58,
121,184,176,14,47,66,162,92,196,119,160,113,231,76,95,127,220,227,238,155,42,16,12,31,
41,192,71,187,246,21,139,51,27,229,241,101,253,158,175,139,118,37,103,188,40,123,82,110,
24,218,121,87,176,204,164,192,22,242,159,252,224,206,179,142,127,156,214,232,243,34,63,130,
175,114,13,213,111,121,3,133,176,11,47,138,69,206,152,124,124,111,81,252,16,78,225,117,
199,117,152,193,190,211,71,5,132,60,133,181,204,236,66,80,254,226,13,33,144,129,75,215,
204,1,216,27,246,186,12,162,77,44,207,205,236,194,158,3,236,189,101,250,99,144,172,218,
191,205,69,79,77,27,62,19,61,168,158,101,119,0,177,194,200,73,141,226,30,157,73,243,
121,13,19,136,229,82,7,191,156,110,23,220,73,65,51,150,121,178,188,238,74,83,250,242,
56,89,20,202,66,206,212,77,181,191,222,2,146,237,188,66,95,132,161,230,5,245,152,132,
70,251,130,152,115,27,78,130,214,88,14,129,167,237,15,89,79,169,68,137,194,236,19,118,
131,180,89,238,172,207,57,58,91,162,229,234,52,133,113,130,195,156,242,218,237,225,55,31,
96,127,36,162,185,55,254,142,245,63,85,208,35,172,177,252,218,150,220,156,144,216,186,184,
233,31,113,33,187,33,70,14,184,180,142,37,201,236,239,170,176,104,170,245,245,56,28,215,
132,227,233,199,144,193,29,196,180,49,186,126,193,242,40,233,246,167,55,119,48,212,40,166,
74,97,28,139,193,70,199,184,202,196,216,240,36,77,131,212,216,115,100,202,196,30,145,254,
243,159,57,142,42,237,172,27,172,214,130,247,81,58,203,98,163,203,210,207,236,136,46,96,
57,103,195,208,238,136,253,183,240,50,128,168,72,246,23,177,233,173,65,207,209,154,125,64,
65,18,216,121,24,238,5,112,172,34,203,109,235,56,243,225,95,127,164,199,246,245,97,183,
164,106,250,101,14,134,107,119,246,15,104,206,233,38,217,211,215,78,125,159,64,139,54,76,
162,213,46,56,221,51,145,157,206,187,196,177,5,11,33,201,165,53,172,212,100,77,6,190,
84,123,108,153,225,211,6,3,240,148,223,112,171,141,81,170,228,168,180,151,143,155,189,150,
122,125,123,229,87,49,91,211,122,71,29,91,16,236,217,165,231,23,98,212,203,140,62,215,
70,242,139,220,19,252,122,11,105,103,65,139,161,52,225,64,149,40,233,65,150,98,215,89,
160,8,115,107,219,241,53,237,222,239,14,105,245,206,228,147,94,49,170,254,42,225,62,60,
243,228,151,104,30,149,156,222,239,1,211,28,78,34,71,126,143,104,224,65,248,82,58,48,
210,64,115,157,113,160,111,127,50,228,84,118,94,184,46,137,239,17,10,133,17,90,75,43,
95,83,114,122,190,152,51,13,15,173,109,5,237,78,65,50,18,146,0,60,195,96,9,74,
88,58,105,75,140,202,11,39,183,112,102,228,173,223,224,206,185,102,255,160,158,220,215,179,
21,186,204,208,239,134,248,6,24,138,2,74,77,160,48,97,192,222,93,223,133,203,176,129,
227,117,126,135,215,36,4,122,179,250,68,195,145,163,185,248,84,170,56,174,99,52,129,221,
217,202,20,214,26,139,195,254,245,115,143,49,114,224,212,190,69,220,118,45,193,96,177,80,
215,127,103,244,189,7,12,242,213,10,74,100,153,7,220,149,124,131,12,235,212,181,185,144,
226,20,72,178,151,206,245,249,58,251,198,79,232,183,125,127,108,134,61,99,134,137,160,166,
162,228,193,213,217,160,164,44,78,164,205,8,211,84,112,99,94,97,146,246,126,100,231,101,
141,165,108,169,217,157,130,19,167,163,175,10,225,5,195,224,10,60,195,25,128,236,133,170,
72,156,211,62,237,123,31,176,111,144,130,52,165,230,164,102,42,83,178,112,53,203,107,37,
13,173,223,28,209,58,7,10,79,186,205,157,113,241,173,18,76,51,7,250,98,84,182,118,
129,104,247,248,133,217,11,224,185,252,113,137,183,220,236,94,124,24,15,76,123,58,192,241,
113,72,202,129,177,46,196,253,60,1,255,88,20,145,118,87,186,75,107,4,35,2,130,187,
47,81,133,193,19,187,18,102,21,75,115,112,49,52,94,180,176,219,147,241,193,188,114,10,
66,110,137,33,194,179,18,75,160,39,15,103,169,246,100,85,239,58,145,25,107,187,38,15,
231,204,43,229,13,225,70,235,204,232,182,163,58,224,210,2,12,162,59,52,140,126,174,84,
152,189,7,176,44,160,104,61,20,49,142,106,138,19,68,89,122,133,223,210,121,175,242,186,
145,236,153,0,31,247,136,114,101,137,139,212,99,71,66,26,123,246,168,12,43,246,95,141,
130,94,178,37,62,104,67,26,200,48,166,179,29,50,38,52,173,95,101,63,248,248,63,177,
198,127,252,148,217,61,162,63,207,5,200,71,115,56,14,157,24,196,211,108,57,218,253,126,
42,213,110,254,19,160,120,129,112,8,229,2,29,167,108,43,31,140,16,70,136,87,25,201,
166,186,133,200,25,192,1,121,83,65,147,196,48,135,196,233,67,63,52,96,116,33,127,31,
208,160,191,10,196,56,68,123,46,80,35,12,124,94,53,87,205,66,138,115,105,251,81,248,
13,151,163,63,251,81,40,242,188,206,218,1,41,210,69,168,37,251,27,182,64,191,150,177,
3,253,60,92,73,160,180,133,75,229,191,77,76,198,16,169,177,141,127,246,8,160,89,218,
7,84,14,243,138,45,240,126,76,113,164,38,165,24,25,133,74,60,64,124,243,43,106,82,
107,106,192,237,124,221,92,196,160,29,36,95,112,43,151,50,37,255,115,156,26,26,24,3,
49,135,230,17,225,244,226,61,187,106,212,77,68,24,22,121,254,183,135,58,41,134,82,126,
43,99,24,118,124,188,148,77,248,80,239,202,24,68,199,29,253,137,188,70,120,198,52,198,
203,169,175,246,218,152,75,101,196,92,136,36,248,14,234,255,218,160,62,18,62,135,203,172,
31,62,74,151,221,249,235,86,112,208,207,3,54,80,29,53,232,183,221,30,68,232,17,198,
197,58,7,160,166,89,74,222,91,138,129,24,140,88,125,54,19,172,190,30,36,80,2,65,
10,204,86,74,60,160,162,33,117,113,96,65,210,167,181,66,165,72,76,87,253,36,236,232,
126,225,240,217,232,64,117,43,96,84,242,125,69,218,14,136,113,180,134,51,192,226,107,108,
96,140,25,160,252,19,103,65,8,212,204,32,76,148,221,86,21,37,112,228,208,52,111,66,
9,241,225,220,56,100,16,39,175,62,228,159,79,25,202,128,178,40,241,231,152,213,59,35,
0,53,77,252,62,210,230,24,129,154,254,172,224,4,172,10,68,64,234,136,78,58,133,252,
218,117,127,3,251,45,163,52,189,251,130,39,109,110,125,2,66,120,187,163,177,120,12,181,
11,107,73,105,196,156,209,119,213,32,22,54,140,230,91,111,161,219,171,237,78,204,209,151,
6,22,148,24,32,195,208,208,51,247,79,221,129,171,131,81,206,105,244,224,40,99,7,63,
67,241,97,79,222,60,36,240,66,191,107,23,26,0,41,170,216,127,243,52,222,61,18,152,
193,79,107,69,130,161,162,98,242,192,156,44,51,91,135,63,208,223,53,18,63,10,47,174,
154,88,35,11,189,188,104,59,244,26,199,128,255,93,111,199,114,193,59,204,246,206,97,58,
117,234,79,148,55,194,150,66,199,101,65,169,41,255,127,86,103,21,98,43,114,208,94,134,
88,21,87,112,0,149,16,148,233,191,221,160,228,177,85,140,180,209,127,186,180,238,2,54,
141,180,109,13,211,169,67,82,170,81,92,237,136,21,226,55,42,27,245,40,187,231,209,108,
202,159,5,138,97,160,132,30,186,154,28,145,26,147,50,249,148,3,5,40,162,13,63,219,
32,166,81,119,35,79,47,142,212,212,29,245,207,4,154,153,123,168,187,210,106,99,83,226,
146,246,220,125,86,55,164,22,154,217,30,26,195,77,229,126,71,231,8,189,136,98,137,27,
29,134,85,183,159,64,151,210,200,246,219,150,194,20,34,156,14,121,189,162,80,181,152,28,
165,37,167,47,88,194,231,176,67,207,112,120,13,245,198,161,22,95,33,159,111,87,18,68,
95,12,72,143,85,112,155,212,241,52,199,18,226,48,8,119,195,34,219,227,200,37,175,159,
60,209,236,196,88,9,234,49,225,130,195,255,4,52,177,220,147,255,244,161,202,216,95,166,
26,203,136,68,43,185,29,72,143,58,81,180,241,40,16,78,248,69,224,117,131,150,81,98,
39,83,178,52,34,86,199,245,74,12,250,56,137,62,148,65,244,59,94,166,224,114,185,97,
136,102,245,85,42,235,202,152,29,74,199,87,171,115,132,236,228,108,65,178,113,145,28,187,
149,145,94,220,231,251,67,95,205,71,146,88,114,212,207,159,81,190,119,60,97,17,43,96,
53,153,210,164,162,119,144,225,100,98,6,125,173,232,190,116,91,9,173,243,155,111,107,117,
204,129,182,49,35,255,209,237,45,145,93,194,173,221,127,135,201,66,99,209,30,188,229,7,
13,154,206,24,225,190,241,57,191,37,253,206,44,111,69,87,70,183,133,130,91,228,239,113,
202,211,217,57,194,230,52,191,190,106,173,248,43,211,226,181,166,30,201,51,84,244,5,65,
141,112,171,128,205,154,192,189,115,80,0,58,167,27,190,150,35,49,173,147,210,48,123,241,
164,219,187,70,201,146,100,65,251,42,80,21,237,48,101,221,206,114,246,40,117,76,144,32,
160,186,61,234,23,85,60,164,162,100,71,24,153,248,14,29,25,218,88,237,187,81,239,124,
107,219,109,184,22,108,43,187,32,230,156,69,54,155,159,62,122,228,133,101,132,225,219,71,
251,181,47,141,110,134,193,24,158,224,77,65,159,25,193,49,217,31,213,193,52,15,22,245,
106,143,184,248,176,12,171,246,124,30,236,2,216,248,213,8,184,139,237,111,219,255,45,208,
213,201,254,239,98,42,18,231,216,30,28,199,21,235,212,184,39,255,223,251,101,157,255,131,
61,33,18,131,188,45,219,204,27,31,99,95,173,7,35,111,12,154,219,181,75,198,114,133,
116,162,35,244,20,169,114,213,253,213,11,138,186,255,6,199,80,244,83,223,99,156,232,85,
246,209,75,235,121,98,218,45,121,6,213,82,182,122,56,23,238,204,203,232,123,202,28,101,
11,171,8,35,242,68,46,236,9,156,81,132,82,82,168,87,49,164,19,103,107,204,182,18,
17,22,139,251,136,122,147,186,6,150,18,194,237,3,15,50,44,145,217,28,246,29,79,147,
21,46,192,99,114,161,203,2,242,64,99,107,50,65,136,220,178,223,6,238,152,146,252,143,
185,188,217,119,64,39,137,42,56,115,157,170,81,142,59,62,238,19,87,2,129,231,48,13,
160,50,134,60,126,35,197,38,129,221,98,198,159,240,118,251,187,40,234,244,204,18,187,17,
39,217,142,220,196,55,82,97,23,12,223,202,247,135,213,16,180,136,155,134,199,115,147,212,
2,36,149,17,250,9,173,119,148,247,184,229,15,57,40,3,18,18,146,206,182,49,96,48,
115,208,93,43,15,158,180,221,112,246,207,3,204,127,229,113,42,19,212,131,118,226,33,112,
141,142,250,223,35,184,92,42,3,180,22,208,138,35,141,230,86,237,244,100,81,205,79,24,
189,66,125,111,205,62,9,62,168,15,33,205,174,151,145,109,168,157,41,208,74,4,64,40,
219,143,88,167,30,227,34,125,241,22,45,249,216,6,112,112,72,109,102,211,154,250,0,122,
86,170,15,162,38,84,163,73,220,240,181,183,45,58,34,43,11,88,245,208,219,188,38,125,
212,216,217,67,64,45,236,220,3,29,90,77,200,206,165,162,73,140,37,102,242,46,136,22,
60,51,23,186,77,176,11,250,207,0,147,139,52,118,118,189,184,21,208,95,9,58,35,14,
203,35,1,67,247,171,33,178,154,20,56,20,187,19,74,183,138,17,6,114,161,23,223,225,
22,196,99,79,75,40,9,219,204,188,192,215,110,120,136,51,65,205,128,58,124,192,108,210,
92,238,45,237,35,244,11,180,234,188,215,91,177,186,73,250,239,171,80,220,122,147,252,138,
220,104,220,209,207,95,127,122,162,9,156,143,103,114,56,31,79,16,74,157,161,213,156,61,
185,66,30,111,92,229,77,214,81,155,151,226,145,28,125,39,165,156,215,142,200,48,228,51,
216,63,23,53,177,203,91,220,42,174,48,64,175,97,211,64,62,219,75,154,146,204,185,142,
17,246,65,207,181,168,81,1,28,104,216,134,32,224,8,59,137,237,89,174,178,195,4,135,
118,45,203,124,213,13,162,240,68,87,174,132,92,17,66,126,180,186,67,107,24,213,228,63,
241,44,160,246,36,211,217,208,245,96,95,167,45,39,83,221,87,103,204,46,222,32,177,173,
111,57,255,38,73,110,230,60,168,228,252,11,227,115,2,120,17,45,11,73,75,255,130,126,
228,3,59,228,22,61,184,33,251,29,9,108,182,95,90,254,229,161,177,115,86,222,219,19,
102,202,170,159,16,71,205,152,38,201,233,98,244,71,97,175,205,243,169,99,177,209,200,66,
29,121,202,226,130,245,143,245,152,5,212,145,246,66,250,191,51,239,20,38,94,185,144,199,
16,107,148,96,148,249,118,159,142,158,87,164,63,81,136,151,173,128,24,254,250,139,133,24,
5,22,191,148,5,168,26,85,136,19,203,22,245,4,81,222,32,156,47,86,212,180,70,129,
200,126,148,210,190,58,205,20,168,194,244,113,230,76,253,42,227,206,158,186,43,231,235,188,
183,196,79,199,20,62,227,14,150,83,43,63,239,212,203,132,111,174,242,104,3,63,164,57,
74,214,176,49,72,64,19,148,153,109,164,39,241,4,196,62,251,188,127,43,33,43,166,2,
242,37,82,36,171,89,194,191,254,37,26,48,114,138,7,244,215,49,47,27,166,160,195,60,
13,45,3,178,210,154,71,152,15,82,160,243,236,122,183,252,141,50,241,44,244,7,5,131,
198,90,5,2,121,83,181,97,52,51,158,246,7,11,68,102,50,136,246,147,114,254,143,109,
153,149,178,44,200,65,30,39,91,97,170,167,222,164,8,1,234,185,141,142,151,17,142,216,
10,59,27,155,42,26,0,57,90,48,88,116,42,70,122,35,93,11,35,208,173,48,189,49,
138,67,199,64,69,154,255,197,134,60,239,8,120,197,3,107,67,82,234,220,166,9,144,96,
78,71,49,253,187,6,238,235,215,213,233,35,164,87,92,92,157,92,164,37,130,17,196,207,
40,107,119,8,237,228,171,129,75,51,179,234,9,87,144,123,166,196,6,216,221,221,8,126,
102,245,172,59,119,16,97,0,179,156,81,145,66,106,219,53,255,165,49,145,223,37,96,166,
185,110,55,251,7,81,245,151,35,243,138,141,33,237,34,255,233,242,80,202,248,103,70,51,
201,51,140,206,244,51,85,38,79,244,51,130,59,100,81,158,190,58,6,211,190,30,55,144,
68,96,39,102,180,213,146,100,160,166,192,39,10,200,137,138,154,124,116,220,165,158,197,165,
147,46,127,88,48,202,145,73,107,148,240,246,70,88,102,34,91,156,59,29,28,9,176,34,
254,18,8,11,94,83,163,237,59,205,219,132,34,171,124,203,1,192,6,188,122,136,154,165,
18,178,95,253,226,98,214,18,40,107,250,115,130,104,169,225,52,54,235,193,129,112,52,213,
123,87,87,17,34,158,226,83,154,210,39,191,25,197,169,222,7,152,225,23,246,145,94,8,
74,226,117,53,17,246,238,225,228,119,35,42,107,34,148,72,57,212,233,197,139,21,96,16,
218,74,168,198,248,242,31,6,110,47,93,236,103,55,218,116,14,112,33,240,238,152,34,81,
79,250,135,26,227,12,90,75,187,94,203,115,213,226,236,14,247,150,195,155,23,135,218,189,
125,250,14,181,96,165,237,197,184,157,22,244,224,223,157,37,128,193,57,189,228,71,223,235,
81,166,130,136,241,75,125,194,151,141,16,138,3,39,138,61,192,220,131,202,232,108,244,2,
181,224,207,109,126,215,251,37,232,77,40,113,182,149,113,63,165,196,159,117,201,119,180,252,
136,227,51,226,160,191,58,76,245,34,254,76,67,124,100,215,245,10,99,72,148,166,202,210,
80,190,14,171,201,160,81,47,105,123,221,55,58,13,222,132,213,222,29,93,176,187,183,72,
151,183,238,230,45,59,248,99,152,234,112,141,31,239,183,225,255,62,73,230,68,126,150,123,
148,206,69,99,74,252,124,176,133,22,153,232,139,24,155,50,28,90,253,197,155,89,97,21,
2,200,176,99,216,247,194,72,120,167,119,228,200,125,79,255,70,226,130,81,186,235,150,192,
79,245,189,3,212,210,69,49,15,146,46,195,58,139,74,71,99,123,43,96,192,255,254,192,
105,2,131,81,197,5,130,106,215,96,136,198,199,211,107,231,181,186,212,177,56,236,161,134,
148,24,75,63,102,215,11,113,4,23,122,103,180,255,10,144,232,244,160,113,62,31,78,91,
105,74,77,81,63,34,182,231,145,28,169,89,63,234,8,63,205,126,61,143,175,236,144,153,
236,48,14,158,222,206,196,208,26,136,8,36,46,137,144,218,173,10,51,62,101,79,251,165,
233,245,141,177,33,21,106,23,159,105,19,214,142,45,253,148,74,246,194,41,85,209,75,125,
231,218,77,94,70,79,217,7,186,28,119,6,161,0,235,145,19,170,241,153,97,238,137,137,
31,50,120,176,109,4,207,122,255,131,142,88,11,3,191,181,29,76,241,246,68,162,186,136,
242,208,127,12,159,132,22,169,47,144,116,189,116,102,95,62,135,52,166,139,161,247,37,193,
188,45,73,235,82,111,198,57,161,54,232,75,140,74,29,234,54,111,166,223,244,143,177,40,
26,33,58,219,31,31,249,117,229,71,241,51,192,87,182,240,211,78,146,63,44,101,139,212,
43,199,128,33,237,100,202,47,27,207,183,120,226,103,15,241,176,95,59,201,25,214,143,184,
246,143,192,68,171,61,225,230,254,52,216,133,35,151,208,159,222,161,57,77,248,35,98,150,
25,95,16,107,118,67,242,103,218,186,213,177,166,220,127,191,221,243,183,168,23,246,95,167,
214,152,206,84,213,193,58,43,116,214,94,170,100,151,183,232,244,11,80,197,237,42,157,22,
39,145,235,163,120,63,244,190,126,52,196,185,12,81,95,53,198,2,252,170,106,64,108,130,
214,156,187,90,36,19,64,175,113,144,74,245,180,174,119,37,73,146,219,205,181,236,3,151,
217,189,42,188,30,74,188,169,188,220,60,79,171,83,9,135,8,248,45,61,158,136,183,0,
174,104,245,8,10,209,224,14,229,198,76,112,113,217,87,72,23,171,48,91,4,163,153,183,
192,59,116,16,198,161,143,124,88,82,173,123,174,4,146,130,1,153,211,232,53,114,111,151,
38,108,33,115,86,249,169,152,195,192,160,255,11,154,181,27,196,234,81,175,142,184,239,97,
127,179,75,64,130,181,243,227,218,123,238,180,196,47,83,92,4,244,68,74,16,41,10,25,
237,51,82,208,112,69,47,117,128,152,58,229,157,132,91,177,15,36,41,147,11,212,22,185,
187,153,46,111,1,41,33,201,212,241,131,86,112,85,245,212,142,249,54,88,20,128,197,179,
137,12,30,22,56,234,188,99,226,219,194,226,17,139,140,69,53,214,108,83,197,73,201,64,
23,186,117,251,210,208,253,197,40,12,64,195,164,51,104,131,153,142,220,158,69,199,217,111,
161,157,223,2,226,32,20,80,149,154,78,228,11,7,18,215,209,225,86,168,25,178,72,22,
250,2,197,254,79,75,0,133,72,37,65,84,120,217,27,140,108,81,93,134,58,175,16,50,
233,210,131,214,108,226,231,151,245,220,183,155,29,98,23,154,192,26,239,213,236,164,196,109,
202,133,118,37,247,149,216,69,242,151,122,191,238,69,241,107,175,29,75,64,22,219,37,54,
34,180,31,103,186,50,34,128,87,3,6,202,254,0,140,98,69,247,117,34,58,73,114,243,
70,102,230,55,135,162,59,150,121,214,25,211,83,110,220,225,188,138,240,40,3,142,248,163,
27,99,140,185,213,60,14,50,9,3,145,141,60,182,222,167,45,166,162,16,41,111,178,250,
209,193,22,93,174,108,119,88,200,42,72,152,70,239,243,91,20,17,5,156,193,183,57,198,
74,219,45,208,7,53,88,83,50,252,94,168,139,186,166,93,231,230,110,241,47,67,207,193,
102,187,91,174,121,129,181,104,197,254,163,92,90,93,226,13,200,23,61,177,49,251,23,180,
239,193,179,107,23,159,13,117,191,237,206,23,33,223,43,112,95,90,11,35,120,71,133,54,
65,131,240,44,89,215,116,35,226,80,140,117,31,160,48,12,203,138,143,206,73,196,235,31,
57,222,180,125,43,242,158,216,209,208,250,59,141,96,112,97,107,3,218,204,46,87,9,36,
169,187,150,35,47,251,255,10,142,125,171,144,86,217,68,36,190,12,242,197,72,192,2,16,
149,128,210,88,210,157,23,69,136,9,154,208,1,139,144,89,130,0,215,208,64,143,36,4,
189,118,55,145,81,137,195,2,163,137,163,231,104,198,240,6,248,120,178,237,252,68,149,47,
117,196,58,80,23,22,196,194,153,30,244,100,240,46,78,29,223,33,87,139,219,77,232,81,
176,66,9,124,16,247,233,143,216,33,46,143,236,225,90,121,74,116,147,132,131,150,122,83,
169,170,129,40,103,203,208,172,170,176,65,255,103,130,173,74,185,252,247,168,40,215,219,231,
210,118,33,35,1,63,158,148,149,191,112,30,97,9,181,131,92,153,13,90,195,118,3,143,
236,118,44,54,83,37,195,112,253,10,162,102,254,50,152,30,45,91,42,219,105,158,210,65,
61,108,138,16,219,171,250,228,194,167,83,26,175,24,90,155,255,197,44,89,144,240,86,127,
153,44,39,75,208,197,32,196,43,187,206,59,121,127,73,73,107,29,86,231,73,96,67,2,
86,37,166,22,230,103,192,22,213,47,62,167,61,96,74,134,77,95,12,200,41,153,246,72,
91,1,148,155,43,215,195,155,100,234,96,45,231,89,155,189,129,151,144,142,178,192,51,36,
118,118,200,31,241,231,129,203,37,33,143,235,155,98,119,52,173,87,137,37,20,194,32,48,
188,227,170,221,9,56,112,15,180,93,187,74,65,106,68,223,60,125,75,204,154,57,25,3,
178,118,32,108,130,189,160,11,1,86,79,199,173,8,178,195,165,189,155,176,168,118,178,152,
44,218,106,73,10,70,156,40,249,204,206,136,207,60,114,152,152,109,38,46,75,170,123,182,
171,192,102,147,219,141,214,127,243,221,120,89,97,15,204,138,10,201,79,228,66,93,181,200,
176,119,28,80,70,112,132,241,70,155,110,244,82,43,249,95,49,151,69,180,35,72,187,13,
230,25,234,152,216,251,215,244,32,68,16,226,29,96,136,201,191,71,87,210,177,199,235,82,
212,37,110,59,81,152,180,105,71,165,74,248,130,57,177,60,48,120,161,53,142,98,112,99,
111,5,80,42,188,13,131,151,197,188,189,176,27,97,127,169,204,13,145,82,149,21,28,239,
139,165,133,203,207,247,71,94,214,163,57,187,131,145,37,55,66,157,24,166,177,247,38,189,
22,162,129,103,19,55,206,151,197,29,12,61,53,136,205,56,89,56,103,143,148,29,96,97,
5,171,7,211,171,66,6,94,117,209,44,205,95,38,108,32,54,145,167,139,46,118,125,194,
125,26,102,187,90,75,192,182,52,59,36,223,4,210,74,145,249,53,149,160,131,141,155,157,
53,104,15,249,228,250,207,125,64,58,241,195,129,7,244,40,117,54,170,174,202,151,124,110,
189,243,126,67,156,103,149,125,105,163,213,76,176,1,230,192,52,122,126,194,121,30,72,200,
122,70,120,132,102,20,48,185,13,78,117,109,249,153,201,204,98,206,134,163,187,61,2,235,
63,18,97,16,137,245,66,66,67,247,13,211,233,181,208,81,195,99,49,17,123,31,197,234,
92,94,36,48,195,93,71,108,30,157,81,99,140,55,84,83,72,38,132,76,141,198,217,23,
110,88,175,161,68,16,62,215,39,105,211,189,204,249,237,163,174,188,10,71,30,69,69,210,
198,13,48,107,244,104,83,80,253,79,104,174,74,84,107,48,36,245,118,139,47,183,213,244,
105,159,140,116,165,37,170,170,254,135,187,226,253,170,87,167,63,217,102,147,121,77,69,155,
144,189,213,145,52,41,213,55,34,133,223,88,8,126,123,57,181,62,202,174,4,175,9,221,
53,206,187,109,155,59,118,212,176,16,28,153,185,16,108,16,199,189,175,177,127,97,208,230,
185,244,31,51,24,252,38,184,254,40,40,108,163,70,183,29,83,49,193,17,136,93,211,71,
141,195,225,231,240,151,98,123,54,46,62,203,16,50,253,160,226,26,128,243,15,173,148,206,
144,11,0,81,166,173,251,156,62,220,112,66,104,27,130,63,64,250,106,186,147,160,135,217,
65,230,69,125,67,33,220,52,85,245,47,116,43,33,115,77,16,149,228,17,177,164,1,66,
76,180,15,193,116,65,26,236,74,223,217,191,17,80,159,214,129,36,89,133,23,146,227,32,
39,128,48,94,225,20,80,252,117,21,61,153,164,7,158,220,212,41,76,125,89,14,26,139,
1,69,185,201,196,74,10,195,146,215,244,173,40,232,176,202,89,178,181,239,246,105,172,53,
177,255,243,88,118,65,218,172,84,113,79,201,53,212,158,102,176,234,177,209,234,23,169,161,
29,223,117,68,140,221,123,150,172,235,88,102,197,83,205,56,31,216,232,33,216,197,12,143,
126,255,25,211,46,100,179,102,82,198,168,5,217,62,168,7,141,218,105,205,181,100,124,236,
176,69,105,143,174,165,154,3,130,149,236,117,230,129,159,144,38,158,155,4,45,255,9,181,
201,36,11,21,183,144,228,64,246,128,53,197,248,113,223,211,22,254,214,201,97,46,57,240,
19,121,160,79,236,7,231,87,1,76,148,3,92,155,201,24,222,23,141,93,14,15,150,200,
67,131,133,189,48,85,51,7,170,9,122,71,94,104,24,112,54,4,98,218,191,202,196,230,
238,97,169,246,95,69,240,193,33,104,132,253,108,188,239,149,29,98,72,227,173,226,163,114,
76,122,65,100,152,39,165,11,9,150,165,193,103,220,243,207,48,136,21,0,21,22,37,161,
124,120,14,239,98,175,67,81,249,110,2,61,14,167,158,233,180,122,2,14,96,62,62,198,
193,184,31,170,124,87,172,65,143,230,70,194,111,136,105,244,247,28,113,230,78,202,25,205,
244,157,57,104,195,41,116,41,32,33,53,145,192,247,162,5,161,50,47,55,104,2,89,252,
24,150,155,219,87,208,151,154,249,69,217,134,136,212,185,3,139,145,217,54,12,221,124,125,
91,154,212,191,37,234,53,1,114,142,245,10,248,48,47,57,118,161,65,176,226,122,138,197,
146,162,202,67,71,120,156,109,22,4,204,129,212,8,45,34,180,224,129,224,237,188,157,180,
151,171,2,35,138,194,237,153,170,94,200,66,199,218,211,101,210,28,175,75,69,141,92,112,
38,255,228,234,222,47,222,1,189,200,93,206,209,123,64,95,96,175,87,123,33,164,124,39,
95,8,148,106,143,11,18,46,40,175,211,239,72,195,143,79,63,98,69,7,22,187,217,69,
20,140,212,107,52,81,63,98,37,93,162,80,156,102,236,161,135,61,54,225,1,109,28,222,
123,21,115,96,154,158,200,22,152,190,155,247,122,99,111,23,178,141,5,65,219,70,97,101,
108,76,136,196,77,113,10,47,104,173,56,45,168,242,87,167,145,25,180,96,47,79,18,89,
194,168,241,246,75,45,95,164,248,84,118,19,6,229,156,236,166,10,83,31,121,184,104,206,
214,217,195,170,135,211,234,51,167,119,132,167,238,235,66,67,77,159,210,209,232,14,16,81,
12,94,233,48,134,40,245,146,96,176,210,35,244,191,173,216,83,107,18,157,93,252,48,237,
190,208,39,133,119,201,118,6,14,231,236,47,183,218,67,26,57,27,55,241,160,92,17,214,
89,12,196,23,49,96,170,237,57,35,231,46,7,45,122,81,219,113,220,76,87,52,169,230,
81,173,101,11,208,60,41,237,245,90,192,120,225,89,77,12,48,212,188,133,3,3,123,215,
173,11,144,223,85,244,159,240,213,198,38,107,123,178,143,127,150,130,5,95,99,32,239,156,
42,52,97,233,114,230,207,147,92,66,168,50,32,167,46,76,205,17,60,136,37,15,64,250,
185,47,146,204,120,1,208,97,194,237,38,7,41,136,197,139,195,6,23,92,50,187,161,143,
47,90,37,201,52,206,100,229,213,41,132,103,71,136,44,226,108,78,42,32,243,32,141,213,
45,130,185,111,29,115,87,208,18,1,59,171,181,31,14,139,28,232,241,23,192,20,79,149,
162,251,19,6,223,224,106,100,9,173,195,114,173,91,183,49,185,240,204,12,185,229,18,185,
110,57,39,1,218,143,4,160,47,31,122,3,168,158,214,26,71,106,182,87,224,64,254,101,
194,98,129,158,43,28,208,12,2,118,234,15,113,75,35,99,65,85,6,224,254,50,154,198,
53,195,183,235,204,206,230,33,183,191,121,255,231,193,77,189,92,87,193,189,134,139,116,248,
36,204,15,90,97,213,227,104,207,28,19,52,65,85,4,193,69,34,220,49,181,152,155,19,
242,183,225,33,164,2,212,35,164,47,168,99,181,53,37,45,184,246,55,161,204,44,125,93,
78,217,90,249,96,62,6,86,214,204,150,243,52,114,181,200,38,30,166,84,158,16,66,144,
76,68,65,238,49,96,175,86,200,212,99,59,198,115,250,83,255,26,252,149,145,207,217,69,
28,225,97,128,28,87,32,60,247,57,133,96,126,114,180,125,194,243,45,171,153,239,137,121,
68,59,48,152,179,228,128,123,92,97,147,192,87,8,205,75,208,79,148,173,115,107,126,251,
242,162,126,214,155,17,47,83,124,95,104,185,111,23,5,111,208,50,170,253,147,12,33,20,
214,201,37,94,224,238,85,206,196,195,157,43,35,84,92,102,138,226,243,57,155,85,81,175,
154,116,67,247,30,155,210,198,198,11,95,47,242,142,159,136,194,55,235,5,221,193,160,90,
174,10,134,244,224,13,85,207,239,49,23,3,79,129,148,254,18,201,227,32,94,2,167,159,
23,111,45,42,71,7,12,201,253,33,237,154,225,249,86,90,160,126,23,53,105,146,169,205,
23,106,42,60,1,184,132,228,73,159,82,102,67,148,214,198,107,107,234,3,65,142,236,217,
206,63,75,84,126,15,183,193,252,178,164,233,128,116,3,70,234,193,28,176,141,141,122,210,
126,37,19,253,54,38,210,171,225,62,172,77,13,238,101,117,131,193,154,65,6,224,83,203,
205,104,188,83,190,160,58,171,110,74,142,206,36,54,176,224,242,169,108,138,96,181,103,162,
187,254,136,223,8,16,22,18,182,22,194,237,194,225,50,13,72,170,180,38,149,73,191,203,
171,119,5,76,170,224,58,31,155,27,195,20,17,99,225,145,161,74,54,149,54,75,67,191,
157,152,176,135,214,0,48,121,220,160,225,59,252,169,154,247,226,245,82,63,102,9,186,14,
3,176,242,157,85,179,48,227,61,249,124,47,104,165,168,28,113,184,87,229,155,79,161,73,
198,252,51,8,45,0,194,217,227,136,78,248,105,212,175,34,171,0,20,204,255,137,194,96,
24,190,211,23,62,49,65,195,106,110,239,153,249,64,103,83,216,197,170,44,143,230,222,24,
251,172,152,73,69,33,84,208,164,217,222,3,15,209,137,78,14,84,142,80,196,40,108,217,
130,90,248,6,43,217,207,203,229,192,46,156,252,67,29,35,234,31,126,78,185,251,197,1,
43,120,172,167,155,130,79,182,181,240,255,143,163,92,113,36,54,87,117,66,44,126,9,66,
139,49,133,149,45,109,203,13,99,34,111,163,17,10,96,231,177,132,173,158,248,194,108,120,
113,171,113,210,133,193,183,179,207,89,132,242,174,211,238,139,39,57,57,255,87,251,69,197,
199,125,73,190,185,59,161,168,24,76,24,190,195,119,47,130,4,76,198,173,99,138,77,147,
83,185,161,148,214,4,207,30,218,139,240,156,148,171,252,196,115,117,27,243,127,58,195,130,
4,43,219,136,127,41,223,116,27,127,120,223,113,206,241,202,204,21,209,76,144,81,106,5,
247,141,157,98,159,94,153,1,18,11,234,215,222,184,141,114,117,81,12,165,163,80,187,178,
211,193,75,78,181,66,222,24,54,190,72,46,151,64,225,73,160,83,178,251,229,1,202,244,
33,134,20,204,11,102,124,205,1,216,90,228,15,128,252,247,201,27,112,172,20,183,19,248,
232,230,31,84,191,230,187,216,41,8,131,185,33,21,171,33,244,212,157,149,157,124,9,204,
255,85,134,212,213,67,236,63,187,88,11,222,204,80,196,182,25,135,175,230,5,243,146,75,
78,101,225,181,217,245,23,133,95,230,117,18,214,231,94,45,176,228,36,93,128,191,110,236,
40,198,188,216,1,80,132,216,78,41,237,40,204,189,140,180,118,38,204,253,20,95,211,195,
68,146,151,206,203,224,244,172,191,109,2,77,13,117,90,169,219,51,90,2,116,149,253,151,
34,253,170,242,132,62,26,44,229,44,59,190,21,30,156,108,187,255,126,136,40,2,167,32,
232,237,168,111,206,59,5,127,128,6,218,104,176,245,47,224,26,194,226,8,134,63,188,13,
91,18,50,23,191,27,134,90,70,149,158,226,90,118,139,212,140,84,232,113,116,115,124,159,
182,242,57,135,85,133,245,209,231,99,152,6,206,65,168,224,207,169,233,79,225,241,224,102,
192,41,206,133,138,4,7,233,49,227,242,186,34,243,178,217,240,180,8,254,136,183,169,255,
233,251,173,34,61,44,227,54,12,51,78,198,58,50,131,86,215,205,19,180,231,152,237,144,
172,231,183,119,183,111,179,35,44,165,153,181,211,183,133,71,38,197,66,148,252,223,160,211,
179,145,99,29,85,146,240,48,163,57,81,185,197,185,122,39,106,223,81,52,95,251,244,147,
82,204,177,46,172,170,189,121,184,254,176,235,209,30,255,176,141,186,101,52,196,33,250,224,
64,149,178,127,118,138,38,17,226,160,135,43,9,105,253,118,61,226,16,157,180,221,163,105,
122,237,218,70,223,26,28,146,210,109,231,143,63,3,155,79,129,75,28,101,132,199,61,213,
184,12,220,68,204,86,244,62,83,211,145,177,20,16,62,168,218,162,91,66,202,187,112,49,
98,119,223,94,86,24,121,23,102,205,209,74,27,254,242,10,101,250,210,27,119,36,239,96,
103,61,173,227,204,213,147,79,87,120,39,78,161,8,59,33,233,58,193,192,38,52,220,184,
48,209,202,198,34,253,4,252,238,208,33,224,29,137,89,176,85,125,219,55,73,244,192,252,
67,29,73,150,198,135,198,37,113,226,27,144,56,244,85,216,184,37,52,147,128,163,118,47,
250,180,233,9,215,205,90,204,51,11,189,50,23,105,122,158,180,18,141,118,132,238,95,149,
176,211,190,145,221,98,50,61,150,135,175,66,26,52,90,253,107,232,67,33,75,100,93,89,
35,148,216,60,216,229,87,243,193,56,215,36,1,221,165,61,129,5,213,108,114,105,73,15,
106,67,8,160,248,119,98,248,14,115,149,161,194,159,16,210,39,88,132,112,196,41,29,210,
153,217,191,101,125,231,67,108,21,64,137,73,53,159,194,247,172,149,210,131,132,156,168,38,
229,45,134,223,164,246,168,120,11,220,168,112,113,242,81,214,74,190,151,246,5,30,19,129,
0,121,80,88,32,174,251,208,59,131,255,176,42,96,102,122,116,163,123,131,178,203,189,117,
5,241,106,148,228,208,193,3,169,61,248,34,4,7,235,230,7,203,236,118,120,242,255,200,
201,5,148,243,203,66,49,43,112,115,192,128,95,7,6,121,189,121,143,110,82,160,5,63,
3,66,37,37,237,161,185,5,170,230,67,151,150,213,127,146,146,73,248,8,2,126,119,61,
112,216,243,63,39,125,18,4,41,214,197,242,73,87,155,199,32,3,61,202,43,52,47,104,
133,253,147,47,28,24,124,8,152,220,69,189,247,30,218,161,139,135,54,224,105,54,42,235,
78,1,64,225,251,142,70,253,156,186,36,151,247,55,214,110,68,179,196,236,62,85,158,158,
156,198,124,226,45,20,235,34,123,110,140,97,18,183,16,117,97,136,75,14,196,165,129,169,
239,142,182,213,199,122,197,64,106,247,227,175,69,187,42,131,48,209,40,233,54,33,154,76,
161,149,4,116,98,36,183,109,145,99,44,83,139,204,168,236,196,165,211,205,194,192,178,145,
0,12,78,130,224,42,12,10,147,197,133,222,218,68,49,47,128,186,253,218,73,32,150,133,
155,93,47,226,237,64,123,242,254,213,205,113,145,83,99,142,86,120,93,138,184,238,208,79,
254,155,211,68,129,7,98,85,89,64,21,59,56,33,17,208,27,246,248,96,192,19,80,170,
130,79,5,248,144,52,154,214,217,158,28,80,200,182,106,158,216,185,78,23,245,58,125,246,
179,135,194,254,254,46,155,153,49,111,27,104,36,214,161,16,215,7,113,253,139,143,251,15,
79,224,171,63,220,0,100,185,2,250,177,62,94,129,195,86,251,143,69,232,190,6,170,198,
90,194,157,187,23,120,49,221,162,66,65,189,133,155,42,38,22,0,99,188,212,9,97,13,
253,150,139,188,52,251,180,119,17,27,107,45,114,205,187,183,55,175,213,43,76,187,82,53,
242,79,143,31,176,2,77,179,247,136,139,126,104,209,101,69,238,92,45,184,207,15,143,138,
83,135,223,229,172,158,218,216,224,35,179,146,222,143,126,223,22,222,1,26,81,229,89,123,
131,103,152,38,6,128,226,195,59,214,34,245,202,53,125,160,5,136,26,160,245,49,2,74,
238,25,43,70,82,213,229,189,180,80,87,109,14,172,23,153,132,174,132,81,109,182,195,121,
102,130,85,107,69,139,197,128,196,194,177,184,35,105,19,163,215,22,71,124,116,211,56,107,
223,224,24,250,15,81,115,71,42,106,63,110,206,200,7,122,153,44,202,42,124,114,159,125,
255,137,215,137,146,216,66,105,220,144,100,131,97,167,27,124,244,40,2,130,28,12,158,192,
138,46,250,88,210,50,234,225,162,121,90,241,61,236,81,56,254,160,216,210,96,230,62,55,
243,145,109,136,252,148,0,34,128,161,137,88,131,200,248,56,141,91,252,202,53,25,63,166,
99,238,157,34,60,43,229,240,138,244,219,189,212,19,240,183,238,59,215,113,147,142,201,150,
27,0,7,185,236,61,38,37,137,15,205,64,242,133,50,190,15,249,160,237,109,236,157,32,
18,189,236,189,172,27,98,128,66,146,192,123,108,150,222,74,189,90,151,135,23,174,52,181,
150,83,160,132,40,34,161,254,24,77,183,2,190,80,160,191,126,83,31,3,71,15,128,99,
160,0,27,7,193,184,134,227,240,174,253,48,197,5,52,233,189,238,145,190,22,47,156,115,
202,128,184,32,179,201,132,123,157,139,77,67,35,9,83,160,221,55,136,213,201,88,240,54,
66,99,127,185,234,86,168,153,181,254,85,111,42,7,131,36,176,42,172,154,95,34,32,161,
136,136,157,218,3,56,186,189,144,217,97,228,32,175,181,39,196,216,172,193,146,233,226,246,
143,74,224,38,51,183,140,72,224,89,118,202,209,199,18,145,93,245,67,116,160,16,149,21,
20,110,39,49,253,173,167,119,109,87,165,27,93,236,82,219,195,78,253,129,137,239,213,23,
33,133,62,205,35,110,172,190,130,128,178,200,42,153,128,37,130,132,124,137,182,132,25,28,
2,50,199,135,149,179,168,138,133,181,81,177,180,4,90,17,222,175,32,87,38,106,81,125,
18,129,141,133,148,1,75,147,255,19,138,173,29,86,130,250,168,123,194,87,47,162,243,242,
208,206,192,177,244,143,23,25,93,166,140,218,40,72,237,45,47,231,21,37,108,20,136,18,
168,153,190,222,39,11,94,190,102,55,249,82,153,101,62,56,10,62,213,51,79,115,187,44,
154,63,21,190,134,129,157,7,177,11,13,187,120,125,19,188,18,44,109,161,103,111,36,60,
63,236,122,146,241,90,132,31,0,115,87,5,229,16,218,224,41,121,53,115,42,105,126,134,
4,141,136,191,144,128,49,60,26,181,4,250,127,248,38,185,61,229,176,38,52,29,200,186,
44,240,220,78,216,202,43,102,12,124,112,94,251,239,24,101,234,44,159,116,122,209,61,246,
131,248,81,25,201,15,146,190,203,212,14,24,211,48,217,4,28,164,53,76,190,214,64,27,
208,133,24,174,225,133,10,24,191,51,203,124,94,56,116,98,19,150,160,210,72,93,216,20,
215,139,12,129,9,124,169,116,144,238,202,39,15,216,21,220,82,228,239,173,177,120,59,243,
203,6,78,34,196,173,57,192,61,198,242,88,208,108,89,95,195,54,240,5,108,240,173,17,
5,41,59,53,93,248,238,101,25,177,200,199,138,9,133,62,62,5,222,201,11,46,84,86,
250,223,44,26,115,95,182,222,120,32,40,179,46,194,158,135,76,155,146,214,231,161,241,206,
199,191,87,154,45,159,177,109,88,116,216,160,207,162,236,177,128,249,36,73,46,50,54,251,
109,223,209,12,75,232,49,21,3,102,193,226,253,60,216,238,213,145,32,143,219,200,245,175,
69,59,203,49,228,25,99,220,49,244,15,41,196,250,36,222,194,127,218,230,102,74,140,192,
191,250,33,102,233,39,12,197,58,68,219,195,81,129,234,50,54,151,204,106,77,255,115,78,
219,104,147,7,104,235,156,172,50,245,103,243,238,95,199,31,217,245,93,253,6,177,26,168,
25,30,209,223,171,150,237,173,149,47,9,54,145,20,40,183,134,194,193,232,240,42,237,243,
183,91,47,216,206,175,89,12,45,227,48,4,125,203,101,229,84,110,65,231,10,161,245,197,
178,64,162,26,144,150,186,104,127,99,196,213,70,23,24,201,157,52,29,197,173,30,130,194,
100,244,59,69,141,200,248,77,171,119,63,169,112,22,127,172,43,72,201,199,133,177,208,235,
128,224,108,43,173,240,187,3,12,195,1,184,219,207,140,83,56,86,120,237,150,214,242,171,
135,73,237,187,201,173,65,203,171,157,28,243,248,63,204,11,68,198,79,164,16,83,247,249,
58,118,79,89,242,119,100,181,62,210,214,27,36,52,192,19,214,72,0,218,40,54,215,95,
8,129,185,235,208,195,206,14,183,41,27,33,178,32,46,95,104,89,231,131,37,209,53,35,
94,55,122,152,226,207,34,65,203,156,125,161,65,30,8,205,54,222,221,161,236,129,211,27,
53,232,4,173,8,60,181,253,85,35,101,222,40,241,214,21,73,240,89,210,240,18,1,12,
189,235,188,12,16,85,182,210,143,67,160,140,146,74,9,235,5,82,234,209,25,24,199,232,
1,42,11,220,229,158,137,197,38,132,134,176,130,235,156,131,157,111,210,240,242,207,4,62,
191,211,249,46,126,113,143,60,106,158,25,173,158,44,50,80,22,123,99,130,73,229,207,72,
180,94,56,179,144,197,211,169,250,32,19,78,178,29,68,209,65,109,118,254,250,111,132,64,
22,211,249,163,248,8,37,255,181,104,220,28,94,159,208,44,154,180,147,85,84,172,156,44,
98,171,181,77,70,110,27,221,252,93,63,251,133,76,159,223,38,195,184,244,169,251,26,164,
161,4,54,228,21,235,101,4,89,21,228,92,189,137,110,242,135,219,107,216,201,132,64,82,
176,72,16,192,58,87,21,234,48,209,65,165,203,131,104,143,75,195,211,198,4,52,208,238,
74,156,206,170,167,96,218,199,0,31,198,133,244,151,32,103,251,27,41,7,111,152,244,203,
137,80,72,235,155,61,224,127,35,195,89,135,175,218,69,159,23,239,85,30,84,54,69,224,
18,215,236,178,158,36,251,40,242,155,75,136,34,239,132,138,211,152,253,237,49,103,118,195,
143,244,210,185,20,175,51,125,184,147,12,45,82,95,86,51,192,134,21,189,196,25,189,2,
84,79,32,7,36,201,186,206,213,21,10,229,98,190,13,73,18,152,175,69,217,100,168,231,
48,71,172,82,135,198,103,225,91,35,111,123,1,4,90,252,147,152,98,75,238,154,59,41,
34,216,197,37,139,3,45,252,70,30,188,5,160,84,149,68,81,246,202,127,202,17,21,229,
1,113,110,149,141,45,248,129,170,162,210,101,199,199,9,160,218,253,236,160,135,212,213,209,
30,177,248,221,78,39,247,90,92,20,31,60,228,207,119,7,131,3,122,50,92,85,180,156,
143,123,67,195,61,131,231,216,234,177,108,254,110,151,127,72,5,165,157,180,96,16,231,166,
173,75,158,148,177,85,84,91,8,178,76,10,107,98,228,15,66,188,12,181,205,144,226,110,
190,30,145,251,165,99,122,170,200,140,187,16,60,42,59,22,92,146,137,25,170,190,12,80,
60,160,227,165,216,129,100,47,21,141,185,163,57,115,169,55,8,129,19,96,217,148,30,171,
40,174,27,79,150,9,17,31,92,74,95,101,237,134,150,44,136,241,34,167,188,151,159,213,
65,212,116,128,62,103,174,212,217,34,50,154,163,161,14,17,150,53,229,172,154,83,172,131,
98,161,180,23,172,236,154,176,191,123,187,37,78,170,77,103,222,22,97,180,6,135,80,242,
157,182,210,0,136,232,224,145,127,22,123,166,236,4,91,159,4,209,182,6,90,50,156,87,
133,151,178,225,193,251,251,204,120,58,86,243,126,84,179,185,249,245,170,89,252,238,38,94,
209,105,78,128,189,69,203,168,74,217,50,141,84,45,199,177,186,137,150,128,74,48,41,13,
147,76,167,95,198,198,150,193,245,147,193,209,205,126,230,59,6,147,188,106,248,70,166,65,
179,62,156,70,158,173,61,171,127,135,232,56,106,106,152,8,212,14,161,44,252,86,52,72,
28,89,76,238,217,33,136,200,204,43,248,181,145,100,230,85,136,73,27,156,1,17,228,176,
105,88,160,202,70,247,190,124,125,205,97,110,5,134,159,84,81,182,176,140,106,214,144,130,
161,103,54,70,60,172,216,241,242,79,164,247,67,227,118,129,72,219,90,168,169,172,38,117,
34,11,121,93,114,132,238,93,190,243,86,69,122,72,143,70,131,206,215,18,76,243,239,211,
162,167,219,85,141,166,247,188,15,178,68,182,65,68,12,17,44,48,225,15,41,224,65,159,
85,50,147,130,59,10,158,210,244,121,225,23,204,158,158,57,45,4,9,24,205,36,173,245,
15,9,225,242,158,53,27,73,204,208,91,163,168,23,59,254,99,122,1,173,202,14,49,64,
69,225,184,42,232,160,41,123,88,84,196,49,76,57,21,223,162,128,86,67,133,36,59,224,
228,207,84,89,49,156,245,59,45,92,151,141,234,191,170,38,22,198,90,42,60,245,125,49,
43,6,132,196,190,232,187,109,37,138,124,92,118,152,103,246,171,220,56,94,216,128,131,229,
0,150,141,45,54,136,66,252,139,28,86,124,79,162,61,15,252,185,233,89,151,44,222,176,
125,96,190,80,169,35,118,236,154,153,53,101,97,98,96,231,78,207,251,241,115,182,241,84,
16,84,228,109,178,53,225,228,63,202,74,171,111,125,231,248,69,179,162,12,75,239,27,159,
194,82,164,217,9,78,129,9,228,212,168,234,156,178,196,219,58,42,116,153,86,117,251,216,
194,14,85,91,48,220,82,3,156,237,47,218,20,187,44,46,90,166,227,39,244,149,104,198,
119,163,108,138,252,55,129,11,149,52,85,17,71,76,63,67,121,231,254,242,253,220,248,250,
82,223,175,154,124,10,23,18,207,194,98,226,148,190,44,167,74,115,57,34,127,6,87,33,
227,236,103,220,130,182,148,72,205,18,221,171,46,253,202,144,196,145,180,255,251,69,102,48,
138,40,130,101,152,11,9,38,65,192,6,6,211,204,1,172,62,33,175,110,164,56,9,188,
222,34,243,20,241,34,30,193,37,120,73,176,38,207,248,143,102,77,194,197,205,141,58,24,
5,75,221,111,106,112,19,67,127,32,63,164,203,102,92,86,196,185,69,162,61,184,76,105,
218,10,102,203,48,111,186,249,158,152,86,165,81,98,221,109,199,207,74,225,120,213,217,128,
115,162,76,114,142,35,22,71,57,214,183,153,234,152,116,111,182,219,0,179,44,114,83,219,
41,178,12,3,242,227,239,204,110,9,136,56,254,0,217,208,147,103,121,101,131,82,24,63,
13,74,93,130,114,5,108,228,9,36,12,160,220,30,173,110,111,35,2,243,159,179,47,53,
143,75,95,86,36,90,131,167,4,225,132,239,176,50,72,28,19,213,65,164,244,225,52,107,
132,171,111,179,185,45,229,247,189,178,58,243,79,32,206,212,184,178,229,108,33,202,179,126,
42,15,255,96,247,210,6,230,85,1,250,23,131,55,35,72,68,249,103,174,204,138,153,37,
164,210,141,70,55,145,89,194,3,208,231,0,77,14,40,227,132,174,152,198,72,186,68,204,
25,101,55,207,67,233,116,31,32,35,193,76,97,240,171,54,85,3,68,197,176,172,117,80,
227,70,11,5,193,44,230,104,67,108,254,125,33,89,173,122,184,42,195,183,212,117,222,128,
239,83,132,181,105,156,111,200,226,88,22,154,86,91,46,246,19,71,205,195,37,79,2,212,
2,161,20,30,31,249,208,157,235,74,202,18,89,100,137,255,52,252,154,142,146,230,116,234,
8,137,80,20,224,132,45,59,125,167,22,55,114,53,177,136,205,56,32,168,40,92,167,176,
37,138,108,61,246,57,189,55,181,154,167,119,52,195,221,14,221,209,78,165,122,242,44,189,
246,213,90,207,186,126,33,27,79,210,46,101,24,176,12,173,153,29,77,54,207,81,26,35,
163,128,99,94,75,1,136,140,162,225,46,63,242,110,252,43,233,6,11,156,225,140,97,14,
52,150,176,196,210,38,216,100,57,64,15,190,210,125,73,141,51,48,237,30,219,154,156,51,
63,82,244,169,37,201,210,74,209,177,48,179,85,234,21,59,198,139,219,85,150,99,180,95,
211,217,147,170,156,61,57,82,19,15,70,5,182,167,162,185,177,122,176,99,173,50,55,76,
138,67,143,63,222,203,100,89,216,195,64,193,172,230,225,212,14,126,198,182,71,195,110,18,
197,219,43,181,136,218,209,84,77,154,13,243,58,2,180,54,15,249,90,167,95,105,76,42,
127,209,72,4,183,7,139,139,140,103,77,15,133,163,100,66,170,153,88,52,252,127,147,111,
8,119,208,218,127,98,237,154,51,99,240,187,181,109,51,28,186,171,75,23,142,183,115,117,
211,235,165,102,72,227,185,115,188,200,39,110,251,245,195,10,37,202,221,212,183,16,4,182,
237,252,84,112,86,236,51,212,214,135,59,12,173,205,244,22,114,202,59,18,218,74,173,12,
17,108,168,25,236,23,100,219,74,152,229,47,122,46,234,225,74,245,91,133,95,82,226,70,
11,80,39,113,80,249,147,125,208,53,166,195,85,156,217,127,225,223,176,158,120,134,79,165,
211,72,120,158,36,76,120,99,156,72,95,150,155,18,232,19,180,201,30,160,250,196,3,184,
188,104,181,69,120,91,11,168,72,159,143,2,184,78,42,232,240,164,117,23,5,131,247,181,
48,56,245,15,50,81,82,109,137,163,226,146,247,173,189,247,28,167,138,154,232,147,128,252,
98,94,55,175,131,155,32,167,120,254,55,86,206,144,67,97,25,132,230,181,154,73,45,7,
249,47,194,45,63,193,33,111,173,204,109,120,12,151,171,252,125,106,160,17,141,88,223,134,
60,141,48,182,1,20,71,173,198,230,130,127,87,73,129,197,173,124,214,204,82,228,202,5,
70,175,193,59,12,185,173,222,75,115,155,101,97,254,115,193,236,198,18,30,192,47,200,249,
55,182,177,104,173,219,203,253,158,249,9,143,52,222,122,152,42,80,234,96,13,229,231,114,
199,138,198,21,17,253,72,20,83,23,158,28,156,55,73,119,106,59,18,40,183,111,195,164,
18,57,2,13,136,16,133,123,222,106,27,137,209,254,95,214,90,54,122,1,82,74,173,219,
106,130,204,220,48,232,221,216,158,207,220,30,91,43,148,109,226,85,184,196,20,2,148,167,
172,252,135,196,233,175,10,221,220,183,41,8,54,183,255,75,152,52,163,241,254,228,8,228,
195,131,96,4,235,139,178,140,99,39,98,111,204,151,233,36,159,243,185,134,149,174,5,22,
111,92,122,223,73,203,136,50,116,177,36,239,188,148,156,60,224,23,217,73,136,31,129,212,
158,138,144,115,24,87,225,232,70,196,247,190,245,105,26,240,181,88,153,130,12,7,121,139,
132,222,19,180,206,114,18,190,236,37,188,191,234,248,14,182,28,154,74,90,38,205,251,59,
130,52,228,35,83,182,36,180,67,129,149,21,233,20,50,118,245,99,27,96,135,104,218,11,
88,168,215,63,132,137,122,113,4,34,102,112,139,211,93,20,45,32,118,74,112,208,194,242,
13,29,176,31,222,153,10,165,134,96,89,234,217,47,243,37,154,130,23,253,69,20,40,52,
212,225,219,189,16,47,80,174,135,221,6,25,169,101,69,205,158,147,106,93,158,185,124,6,
139,219,53,201,154,177,221,67,214,254,174,43,112,68,33,80,121,53,33,211,193,168,239,255,
90,1,124,190,209,224,242,245,25,212,140,90,145,242,8,88,17,253,73,70,247,212,254,12,
95,85,126,240,80,65,121,48,15,234,204,161,166,135,80,117,241,26,186,42,232,66,4,178,
180,120,59,231,239,225,9,40,254,208,24,198,170,73,103,184,56,55,26,212,144,2,121,239,
37,157,47,253,231,181,251,113,183,20,45,217,62,210,206,123,183,8,222,229,96,188,207,149,
12,131,155,121,51,47,110,51,27,22,52,93,146,192,195,98,84,50,202,61,182,135,113,216,
105,203,49,67,55,15,221,235,37,27,2,193,208,146,120,180,127,171,220,228,100,223,0,175,
132,175,127,68,125,8,254,169,40,153,172,34,109,143,18,92,63,225,73,41,42,6,202,156,
107,44,81,175,229,176,205,183,52,204,245,65,182,199,56,190,86,201,1,223,249,92,91,132,
97,171,130,136,248,117,116,199,33,100,75,184,76,99,139,155,175,178,54,47,25,108,193,15,
141,76,25,222,228,85,134,98,221,155,248,253,113,72,111,157,76,73,99,25,97,50,76,237,
113,239,167,64,242,140,255,218,28,18,103,178,249,138,206,30,206,175,131,176,30,163,181,162,
61,85,76,217,86,67,117,57,132,210,113,222,32,27,226,216,161,171,194,97,6,166,1,55,
40,91,150,57,83,159,54,21,194,49,156,243,149,150,146,232,68,103,167,163,176,187,127,137,
61,223,77,3,208,12,51,2,93,190,18,47,2,9,242,182,241,38,37,27,135,92,241,134,
83,183,180,222,98,190,195,205,16,41,69,105,53,236,59,133,29,206,53,80,89,72,87,115,
88,62,44,202,80,26,108,247,32,22,5,248,75,28,190,160,123,54,177,78,20,98,29,40,
235,187,153,66,82,190,152,117,43,206,192,180,202,211,41,39,148,33,222,141,101,96,203,191,
245,160,150,179,67,70,28,237,54,164,15,184,205,179,248,66,111,127,56,65,57,142,170,103,
135,111,73,97,54,198,68,163,62,124,46,149,238,92,132,233,158,87,79,129,248,149,120,69,
9,8,232,162,40,136,225,93,8,168,86,237,50,129,164,213,13,128,121,167,49,168,84,3,
246,16,91,161,242,72,20,83,198,87,165,61,36,236,94,175,50,146,52,139,137,99,48,211,
107,249,252,177,53,156,95,32,124,53,251,43,56,188,241,73,131,63,180,47,116,140,15,128,
64,82,44,152,226,82,151,185,62,45,206,102,7,190,106,28,36,129,175,109,198,50,137,242,
152,5,17,107,215,161,254,62,124,249,109,91,54,17,238,153,42,139,60,135,83,184,97,41,
4,225,128,67,206,105,134,248,2,106,243,188,254,228,150,189,209,21,236,247,16,193,32,153,
149,23,52,42,217,67,200,213,117,89,80,126,36,61,100,36,209,225,0,63,107,21,25,192,
190,50,201,61,146,243,10,177,201,78,27,17,15,108,202,29,198,11,2,124,238,7,95,201,
66,24,29,157,36,126,29,243,5,12,162,62,96,103,239,125,56,112,219,243,199,46,162,67,
76,231,79,198,86,17,101,89,128,36,20,13,190,68,38,161,164,21,110,86,245,240,200,239,
17,56,57,114,246,129,251,206,50,66,23,252,130,4,53,164,140,167,44,112,153,183,143,44,
133,139,70,221,252,28,78,194,223,221,161,114,82,22,101,66,134,127,88,88,87,54,183,10,
186,228,200,246,229,141,0,70,27,86,27,4,87,170,25,33,147,102,151,149,67,73,148,242,
83,19,157,91,221,243,239,28,99,129,175,138,23,1,15,56,0,99,150,102,234,140,131,36,
199,9,181,69,199,6,10,195,74,131,237,156,5,224,218,60,205,77,42,101,156,106,49,61,
99,94,173,151,199,134,253,230,243,174,73,185,207,194,28,72,127,121,199,109,57,20,149,191,
252,226,57,148,85,184,97,185,109,106,254,211,11,182,113,3,250,222,133,204,118,61,132,59,
77,149,187,131,63,249,197,210,65,140,196,48,154,84,6,251,197,231,192,159,122,189,237,223,
123,121,205,245,82,193,182,178,172,143,25,175,153,165,189,71,221,179,95,56,27,13,142,180,
4,58,232,204,193,43,2,218,41,21,155,121,199,162,129,146,83,0,45,97,32,60,224,104,
3,213,130,190,154,241,29,63,201,241,254,211,157,124,181,103,78,144,9,107,114,21,7,108,
72,1,149,119,117,81,34,97,181,24,165,34,149,195,45,160,169,232,95,19,170,188,255,173,
13,43,5,73,53,5,142,191,30,34,223,27,207,139,60,230,250,145,44,186,31,176,190,93,
78,57,190,66,143,92,230,48,171,87,200,243,151,148,214,235,77,106,241,96,83,232,15,69,
116,174,153,11,247,10,211,10,47,197,211,30,78,33,91,130,66,250,77,88,78,229,145,160,
192,131,93,65,68,44,81,28,38,59,49,39,196,114,25,151,57,59,130,191,96,150,246,56,
94,254,252,126,136,18,149,171,198,112,22,176,133,150,105,227,13,219,76,150,52,15,67,136,
89,167,168,15,138,237,218,113,131,97,55,167,153,122,149,92,119,47,171,8,129,28,92,170,
142,36,41,172,115,124,220,62,69,92,18,173,180,185,186,24,100,79,57,191,208,137,140,80,
244,1,87,108,22,208,220,228,76,102,155,253,166,72,23,217,124,67,120,136,220,189,27,215,
181,35,68,199,63,33,190,124,133,38,218,207,255,155,58,229,252,123,90,65,99,143,204,36,
246,91,200,153,86,244,43,198,137,131,107,227,111,138,31,253,194,98,24,76,109,58,82,35,
204,234,207,36,234,123,151,24,12,55,201,226,8,78,250,68,42,36,72,133,29,221,100,220,
139,94,61,25,31,54,214,182,203,38,146,190,181,52,97,154,212,239,42,32,37,61,39,199,
193,74,166,240,217,88,153,225,75,0,117,52,160,153,39,102,148,210,193,169,86,245,86,103,
230,187,176,105,188,235,68,162,112,124,177,163,125,93,48,154,210,76,126,110,64,137,190,42,
185,133,182,131,158,64,3,64,172,217,197,163,80,4,151,216,148,174,85,117,46,26,31,22,
183,52,220,75,197,43,114,154,138,185,102,25,47,13,15,216,79,50,163,101,247,172,64,45,
70,136,153,41,131,150,160,110,220,232,122,250,95,210,42,136,66,154,231,58,16,239,110,13,
45,162,210,203,146,25,67,135,239,246,213,62,68,10,35,238,125,55,127,164,190,97,183,128,
174,118,254,114,147,107,239,157,113,57,170,89,99,192,245,187,20,38,134,104,139,16,205,144,
18,80,145,253,237,132,183,172,115,233,26,123,247,51,219,196,0,135,3,213,81,200,225,118,
96,122,91,183,173,0,166,21,25,197,33,146,174,17,17,170,16,39,35,78,240,139,150,21,
227,168,3,122,57,201,52,91,254,83,2,183,179,143,119,20,205,249,181,111,59,211,148,43,
149,138,14,112,236,250,132,236,103,136,42,71,32,255,52,79,236,215,233,50,167,204,196,174,
97,91,80,244,38,20,162,13,48,104,78,111,153,142,87,44,89,141,33,103,107,38,194,235,
168,237,207,65,184,150,120,200,78,19,72,185,204,195,174,204,189,213,85,156,225,247,134,251,
26,126,77,230,243,247,77,127,138,197,176,189,52,202,232,212,62,124,204,34,2,91,118,24,
226,234,130,249,113,2,9,25,103,235,132,72,173,216,21,76,40,90,94,72,122,125,199,52,
226,74,212,187,42,44,175,38,91,207,161,189,170,58,236,114,13,79,252,141,97,120,20,209,
232,111,209,26,34,48,181,120,116,139,172,255,84,101,189,26,220,215,251,107,29,185,221,53,
71,21,80,109,148,47,86,219,151,185,128,42,173,42,205,71,116,211,62,209,159,27,133,218,
245,47,45,8,70,146,144,83,84,253,85,169,238,7,65,21,29,102,6,150,192,161,59,124,
241,59,128,37,75,10,35,237,131,13,38,238,201,24,218,124,156,182,66,110,77,216,217,175,
82,159,88,53,186,224,81,175,7,251,206,100,18,147,96,46,160,131,118,244,96,251,31,183,
196,31,155,28,150,255,42,117,102,112,199,136,165,247,147,36,19,97,251,195,239,94,114,63,
86,194,34,141,212,34,176,157,173,187,78,179,210,161,115,203,10,115,161,239,71,224,218,130,
187,31,47,149,154,47,249,39,179,69,21,131,126,4,82,130,76,168,1,233,123,147,119,189,
167,228,37,228,194,119,89,65,7,36,132,82,66,101,134,118,41,152,155,10,26,211,104,154,
191,158,29,199,94,159,103,103,171,77,150,236,155,245,173,208,44,117,127,20,10,133,33,107,
141,225,31,126,14,245,8,183,144,190,59,24,203,69,223,247,126,94,131,247,12,200,168,176,
96,118,80,197,221,68,219,75,236,176,55,198,237,41,144,209,16,8,97,91,62,57,129,173,
201,207,48,255,240,127,63,15,111,129,89,21,220,224,255,146,210,117,123,123,187,196,9,35,
65,241,156,56,226,190,71,130,62,246,51,171,112,219,237,17,65,153,254,145,127,102,81,29,
0,13,33,40,218,145,242,47,37,110,105,251,113,4,96,25,122,173,189,226,157,245,128,147,
147,88,252,170,59,253,210,194,33,27,33,14,7,129,129,69,81,39,75,112,250,29,23,183,
226,154,83,91,161,129,84,244,33,127,107,247,152,168,218,132,126,169,23,153,121,4,234,30,
253,29,125,168,141,193,193,99,86,189,136,245,158,195,201,51,6,5,142,50,240,215,167,102,
121,191,103,188,64,66,154,19,79,35,242,185,139,119,204,157,33,213,130,243,178,177,233,17,
209,135,243,95,240,83,44,114,70,74,134,113,177,8,92,173,140,73,241,162,30,114,71,13,
134,145,54,121,38,231,109,115,91,101,118,68,134,105,14,125,217,246,136,59,0,112,67,8,
211,191,121,180,104,79,1,27,244,77,40,1,168,3,70,155,88,205,66,208,25,175,171,22,
171,148,208,149,179,243,247,156,13,153,137,132,184,70,253,119,252,78,41,193,19,39,43,152,
179,254,90,127,230,146,201,17,109,75,7,231,54,25,218,27,125,184,106,68,161,5,108,99,
65,174,131,181,139,55,54,245,112,117,253,185,140,245,172,5,2,110,161,117,195,132,125,58,
54,215,168,190,165,198,231,106,73,104,91,63,242,124,42,166,23,179,72,197,247,132,112,207,
132,16,162,130,156,193,117,156,156,246,107,248,188,191,111,79,127,9,133,155,0,238,162,75,
146,220,20,240,12,137,176,82,134,145,102,192,250,10,117,24,209,20,76,62,116,165,17,83,
207,254,84,95,188,64,31,224,67,112,229,136,77,121,155,114,64,42,220,19,246,144,94,95,
142,141,211,109,92,205,3,7,106,86,124,84,208,99,30,247,134,64,70,196,98,249,175,171,
87,80,43,31,162,108,245,133,89,91,191,167,186,126,139,57,121,220,79,57,164,126,249,211,
124,4,116,89,252,49,16,37,117,41,168,164,131,183,230,134,207,0,79,106,27,55,200,181,
94,190,83,255,185,112,233,30,58,62,159,245,51,118,89,131,57,50,116,193,48,136,41,116,
0,189,132,75,139,44,10,185,20,169,102,211,124,157,218,250,242,146,168,241,125,221,51,159,
188,79,128,6,18,249,71,15,150,195,45,160,102,12,243,244,185,147,160,36,147,56,195,156,
79,128,19,113,227,151,202,173,245,121,37,123,105,117,76,199,122,193,37,136,93,141,202,130,
150,10,34,79,3,250,28,226,60,212,88,42,3,188,126,204,247,155,245,40,80,138,241,32,
74,236,50,83,35,235,20,183,36,63,110,55,51,171,151,106,81,188,158,15,45,103,222,105,
254,78,165,244,151,234,128,25,58,172,146,8,235,75,212,227,219,251,193,21,87,249,83,97,
127,133,115,241,39,166,32,194,137,241,244,236,112,15,109,90,242,125,180,127,139,111,140,200,
237,134,233,244,130,80,4,193,235,205,234,147,169,101,239,97,243,220,93,194,116,229,40,127,
243,92,137,3,53,22,212,140,148,7,76,177,168,211,110,160,18,215,68,2,17,245,224,184,
78,8,93,229,235,75,215,79,41,229,114,27,73,218,92,170,9,48,180,157,71,236,184,68,
232,81,206,55,242,86,31,212,252,28,185,39,3,177,102,1,211,221,218,135,46,121,217,158,
29,116,253,163,150,182,151,115,156,225,231,44,154,216,176,214,23,94,11,20,86,23,211,183,
83,16,82,221,18,161,27,148,203,68,189,219,12,127,196,26,94,196,39,11,12,115,120,254,
95,109,101,131,53,138,157,166,96,228,163,188,179,176,62,98,175,102,54,71,83,152,87,30,
140,216,171,179,145,150,135,112,229,247,133,255,163,251,103,243,142,105,174,14,64,198,38,247,
171,35,78,62,7,145,244,45,53,211,17,87,2,219,98,60,69,216,222,47,25,42,34,217,
99,121,205,134,34,66,168,37,62,139,142,219,106,248,1,146,102,56,125,46,175,208,32,98,
91,73,150,13,39,97,245,179,133,133,237,118,29,145,11,67,206,246,234,41,10,89,171,65,
237,210,178,84,234,30,92,92,113,163,223,134,15,168,95,221,184,181,38,187,220,55,43,165,
109,206,72,68,72,166,121,137,52,133,144,77,27,206,208,33,150,22,162,252,143,133,2,88,
245,81,78,39,204,162,137,26,132,57,196,103,234,158,27,215,67,20,88,215,241,126,254,243,
38,212,176,135,222,41,92,79,162,174,26,3,104,63,132,227,56,12,86,178,111,67,189,4,
34,46,85,32,158,105,228,12,210,144,243,157,75,159,118,202,2,17,150,108,110,220,217,216,
99,50,23,27,223,176,146,133,181,21,121,186,3,231,25,172,111,139,66,191,131,212,23,21,
3,74,203,67,223,252,144,181,22,82,8,100,114,246,72,97,105,27,77,45,235,116,157,228,
64,112,150,92,225,8,121,105,158,39,50,219,225,185,125,8,63,103,26,251,165,36,132,99,
45,155,195,24,35,11,199,238,184,175,220,216,50,209,232,86,194,163,54,45,138,242,205,38,
194,239,219,251,248,65,32,175,22,95,251,106,234,208,247,124,30,29,103,250,224,248,110,61,
37,47,8,251,247,140,49,135,34,194,166,44,166,57,112,89,218,144,38,163,12,85,30,116,
159,64,208,9,41,66,150,180,29,127,53,243,241,244,253,91,105,44,164,66,14,30,83,88,
216,30,115,70,98,184,3,135,238,90,204,140,249,126,110,12,133,151,115,35,175,43,197,63,
161,44,11,21,208,57,129,99,205,149,165,207,94,175,152,33,210,0,56,178,39,142,209,200,
203,145,77,0,206,143,96,214,53,106,64,188,52,217,67,156,103,184,16,191,2,169,133,127,
114,142,197,120,194,145,220,163,62,23,105,89,11,70,234,156,77,71,125,81,41,207,229,66,
154,117,122,77,151,31,71,138,138,159,106,59,118,38,171,190,85,69,52,63,85,158,161,236,
209,117,54,79,229,91,86,174,193,246,38,91,96,166,88,254,95,111,7,245,240,34,218,116,
21,194,136,5,202,29,121,181,187,56,157,217,178,53,25,209,185,237,44,85,134,228,186,77,
7,163,242,115,243,109,33,157,245,110,146,113,111,216,99,232,173,117,137,163,105,253,156,82,
210,233,19,107,235,25,186,53,210,104,136,147,207,113,197,156,52,129,165,217,1,29,5,176,
191,46,244,205,94,131,136,102,47,110,76,177,242,212,144,81,41,7,253,161,162,106,76,197,
199,176,175,69,196,173,71,163,152,129,193,227,70,42,179,7,46,182,64,8,214,192,59,56,
188,83,167,42,26,218,30,95,173,29,91,246,234,144,105,55,10,204,44,55,248,220,116,75,
136,83,33,214,38,190,70,137,192,127,89,42,135,72,48,208,25,132,62,255,122,90,49,144,
61,252,90,189,208,42,98,89,124,126,22,181,141,247,165,54,53,32,179,166,85,135,194,229,
232,111,137,155,213,119,202,202,197,22,70,255,197,180,45,20,33,2,194,131,93,153,179,237,
241,162,248,35,126,103,92,154,141,179,83,18,17,78,202,207,22,254,106,213,115,75,216,198,
75,91,79,206,232,160,22,173,88,117,110,143,118,86,129,9,212,30,251,227,7,124,94,15,
107,239,39,117,113,23,154,133,159,159,117,22,83,255,172,186,85,208,75,151,96,164,33,115,
151,202,179,34,124,23,136,74,242,136,28,231,136,104,226,135,40,197,253,151,225,132,203,89,
127,51,29,109,250,90,13,60,161,103,154,253,30,76,30,139,63,117,173,11,60,151,217,99,
230,128,54,188,95,64,62,204,53,38,39,106,251,9,132,56,70,156,30,250,251,232,135,33,
3,139,222,176,87,73,236,143,34,247,153,63,102,56,103,186,235,215,223,120,148,96,42,100,
24,255,194,98,124,216,105,158,84,48,97,241,20,147,122,27,163,36,40,87,26,152,115,49,
79,63,83,249,47,195,34,247,146,98,86,175,252,160,133,184,237,15,92,155,149,58,198,98,
165,31,31,91,195,109,134,224,157,81,31,47,40,158,85,7,191,121,150,243,169,7,186,35,
172,114,96,107,223,6,106,154,214,119,41,22,249,218,125,119,111,140,104,48,136,118,8,55,
43,210,153,37,232,107,5,230,239,254,43,2,165,251,106,1,240,14,38,38,77,86,197,250,
235,209,123,60,54,9,218,203,53,57,144,189,141,54,6,106,101,42,210,26,242,110,78,102,
56,23,95,180,18,53,186,43,41,162,73,196,105,97,156,132,110,179,18,15,65,118,143,230,
167,230,233,222,93,192,84,128,79,132,215,119,191,101,103,250,179,116,9,30,216,81,76,169,
179,136,172,231,174,209,77,56,217,227,201,249,76,21,199,236,77,105,85,140,163,246,12,185,
13,62,52,119,131,40,186,225,232,199,94,31,53,103,226,184,3,193,244,166,134,165,17,8,
106,172,180,68,124,72,109,187,245,202,250,69,242,210,9,254,113,235,190,215,203,238,46,46,
95,254,90,208,17,170,5,254,187,220,198,109,84,126,167,192,122,52,192,117,65,28,3,24,
237,76,12,208,230,35,206,1,207,177,152,253,27,129,118,137,19,89,97,207,247,99,121,186,
16,225,19,22,50,185,245,172,203,184,195,159,110,129,218,9,251,129,2,154,160,4,245,194,
114,18,249,197,14,130,3,52,156,125,10,14,44,65,76,79,246,117,37,145,200,22,110,53,
135,173,206,174,164,254,100,208,253,245,63,56,191,178,115,24,244,84,215,220,50,219,209,124,
177,99,151,173,152,207,64,1,79,255,123,207,144,102,124,245,219,249,173,24,155,51,219,49,
52,102,19,78,189,100,232,7,142,166,149,254,7,192,50,14,224,133,208,95,28,252,240,2,
24,114,222,111,137,95,184,122,18,32,28,44,24,182,150,187,122,148,251,219,123,97,216,202,
132,89,132,189,55,119,35,42,118,203,254,215,34,81,106,43,70,160,29,19,100,219,98,15,
89,230,81,227,201,34,37,168,212,101,245,52,214,142,69,12,130,218,188,30,208,225,112,167,
59,245,248,144,212,156,100,51,207,148,50,225,92,181,148,116,140,216,168,213,205,192,180,96,
140,102,170,113,243,98,248,239,167,148,240,208,201,53,196,123,47,113,195,16,94,145,3,72,
246,62,170,185,83,87,8,29,237,164,7,76,78,78,138,77,71,49,22,114,174,199,210,170,
145,44,175,21,141,179,164,240,241,216,106,146,119,50,6,246,95,230,134,34,91,112,207,149,
159,66,120,46,28,105,19,222,164,147,71,74,96,226,73,189,98,125,170,233,83,245,220,238,
184,176,35,8,117,168,153,65,96,123,37,211,65,198,174,149,218,105,178,124,23,19,119,159,
158,149,192,16,238,142,161,89,111,183,45,195,181,48,230,14,145,124,222,181,227,71,9,45,
147,199,34,37,88,83,72,206,32,183,5,81,8,108,8,160,151,61,87,55,64,13,248,210,
59,143,158,248,105,25,83,130,131,114,179,166,208,108,72,117,200,106,224,35,128,132,68,130,
130,48,168,23,211,135,82,216,194,96,35,206,9,82,67,176,77,141,74,244,39,24,102,126,
228,42,7,107,203,32,3,93,121,212,111,158,32,172,198,118,148,126,169,118,148,169,200,203,
221,64,182,221,201,220,91,70,118,19,125,113,27,100,152,106,15,212,136,135,189,42,179,216,
225,13,227,11,53,205,227,221,129,202,168,100,29,223,112,36,21,200,164,35,255,220,212,145,
139,4,198,131,219,46,30,105,106,103,255,173,0,191,150,182,196,95,99,127,28,5,153,59,
132,198,74,255,138,108,63,191,46,115,185,188,117,59,20,123,46,14,178,122,173,227,183,113,
230,236,11,22,161,178,0,77,150,13,201,124,177,132,171,23,140,67,43,250,224,242,72,186,
248,208,220,195,39,70,62,255,64,225,216,130,120,49,29,172,156,213,183,170,180,131,232,70,
168,205,153,107,250,187,213,86,87,240,61,150,59,75,220,68,95,137,155,183,53,78,162,202,
63,141,192,174,95,30,8,111,233,10,242,121,178,248,93,120,200,116,103,56,112,115,233,107,
157,158,198,98,92,113,189,48,63,57,89,176,242,101,39,58,213,135,191,115,30,236,15,124,
66,80,49,222,170,30,48,239,145,254,83,203,196,63,111,74,245,250,105,241,166,218,125,54,
177,91,205,60,71,26,200,135,100,228,88,138,119,198,125,246,126,62,65,207,189,236,232,177,
132,193,88,37,162,225,143,200,123,173,28,13,181,134,168,108,197,89,229,201,113,251,79,109,
95,61,185,167,208,196,228,226,109,215,144,250,112,8,43,52,114,219,122,191,66,181,202,31,
125,125,241,146,248,239,68,137,223,105,199,114,66,198,215,90,109,113,147,254,154,29,105,217,
95,32,60,144,14,67,82,246,145,214,54,121,106,77,9,66,174,40,144,152,94,12,216,66,
236,25,194,89,90,133,212,22,251,154,125,102,152,81,39,31,135,78,95,249,40,9,179,74,
134,226,195,170,221,62,221,226,185,252,72,227,170,125,46,139,102,14,18,109,251,148,106,65,
59,9,213,154,226,181,19,9,110,244,45,192,4,161,40,191,178,243,38,117,191,102,183,156,
104,71,126,171,56,24,56,108,195,119,228,8,4,124,195,204,38,130,43,195,2,97,230,36,
181,14,148,81,195,85,80,82,22,100,144,146,146,84,79,155,181,3,9,161,184,9,167,63,
205,246,215,37,222,84,137,168,138,22,164,165,178,185,228,47,204,76,234,233,143,97,53,6,
99,151,25,228,177,112,19,101,99,205,135,111,242,140,240,239,40,20,184,251,29,178,112,57,
77,93,4,123,8,7,149,178,45,20,85,52,87,237,76,183,47,216,83,141,224,108,235,82,
56,10,23,106,35,240,234,65,176,204,141,207,83,61,241,70,170,196,44,121,220,80,26,200,
218,68,135,247,21,92,65,34,236,36,110,81,112,14,64,17,83,87,247,178,40,1,240,65,
203,176,90,11,97,98,105,126,15,28,139,49,125,35,134,251,118,71,117,33,93,222,70,179,
164,28,93,99,195,106,59,34,252,84,199,182,7,26,56,167,11,22,247,241,141,102,208,128,
198,176,32,201,165,200,245,170,143,178,241,93,24,142,47,183,237,152,30,186,1,72,140,178,
79,28,110,5,133,202,67,39,191,212,174,46,32,32,152,253,145,73,62,79,82,204,61,6,
178,248,232,94,91,197,105,200,120,26,208,247,88,68,63,218,185,95,202,236,190,96,156,227,
34,102,100,47,188,206,64,127,254,77,21,165,44,234,206,85,190,138,194,140,164,239,5,186,
95,73,6,250,220,197,102,80,58,191,216,159,84,191,144,43,229,70,53,209,195,182,31,194,
194,121,138,197,146,228,209,127,154,11,201,200,88,195,6,239,81,175,37,157,82,41,64,12,
25,252,141,241,55,252,169,195,190,151,74,234,27,113,232,247,20,231,202,44,57,190,126,162,
126,208,156,10,210,194,134,10,130,201,169,35,91,182,140,102,125,27,193,215,33,73,118,237,
191,42,10,218,80,169,166,47,190,127,94,166,216,144,109,243,164,231,177,54,97,65,198,132,
175,77,30,61,249,155,147,136,254,200,166,87,161,246,23,128,250,192,218,48,249,144,101,160,
27,120,178,161,188,177,169,157,189,253,72,194,118,4,230,9,232,118,98,80,175,85,94,55,
152,142,210,201,35,134,156,229,117,143,127,66,93,18,233,209,211,181,242,105,219,226,117,254,
10,144,70,138,129,66,213,251,85,52,52,197,56,58,123,94,193,49,50,227,17,31,224,14,
82,155,121,210,67,86,126,19,240,244,116,198,67,143,7,241,120,22,87,184,3,232,113,106,
73,55,168,236,36,150,4,132,85,90,116,70,112,181,21,150,81,134,183,182,27,193,150,223,
116,99,135,83,12,29,188,242,158,197,219,21,114,139,182,178,86,81,105,26,82,129,146,200,
178,87,46,179,112,64,31,101,18,45,253,206,156,35,53,12,5,151,176,144,121,183,152,77,
239,197,173,156,254,0,139,5,40,134,9,76,61,109,16,52,4,116,79,50,16,183,178,132,
184,152,197,251,147,255,250,197,160,2,255,178,80,237,48,38,117,172,21,75,247,48,117,192,
188,185,255,56,0,175,86,239,55,210,22,212,146,198,86,25,248,11,120,25,9,42,1,94,
126,24,222,179,168,45,177,167,116,150,233,179,154,124,85,122,202,201,221,130,5,193,168,225,
108,47,2,194,115,234,14,15,2,99,49,254,48,157,6,101,25,72,158,233,239,27,187,208,
92,80,103,3,34,79,187,119,138,118,43,120,156,237,212,116,131,212,146,202,119,144,41,67,
224,253,50,146,123,53,96,193,197,83,218,31,6,127,85,73,50,81,178,239,175,235,229,186,
28,15,252,237,102,252,226,46,239,251,248,184,251,55,69,86,219,233,62,56,103,76,159,254,
128,107,111,57,129,27,3,84,82,159,170,64,49,176,222,23,155,151,236,23,190,107,87,241,
210,84,188,70,100,33,68,152,27,240,23,174,216,70,37,112,108,202,26,106,58,203,16,132,
32,117,10,5,238,208,60,95,157,191,197,241,242,115,140,61,207,29,200,224,81,127,244,47,
184,202,226,236,50,217,160,190,88,195,126,78,148,49,222,165,7,10,4,26,108,102,238,20,
120,191,63,129,239,27,248,173,232,119,184,143,89,112,69,7,27,227,210,245,68,250,113,1,
91,60,226,193,171,204,66,171,18,144,184,136,245,37,76,138,179,234,61,214,45,152,92,148,
155,96,241,124,206,77,161,95,56,241,89,44,51,44,7,223,218,101,93,206,177,26,163,114,
118,137,218,251,163,224,240,144,210,19,60,90,127,189,25,231,132,130,31,60,196,25,32,248,
150,132,246,171,100,242,156,229,221,26,67,69,252,165,225,14,10,166,13,78,40,52,20,102,
78,168,151,250,126,3,0,5,3,27,4,106,30,25,135,169,19,60,83,176,220,50,147,199,
218,98,247,44,13,124,207,222,171,53,13,50,136,225,128,46,84,234,223,38,109,29,163,159,
145,173,225,171,18,98,105,252,194,176,26,50,242,41,100,214,32,97,251,18,22,154,138,102,
139,178,213,245,81,201,3,195,228,31,122,4,33,13,229,251,91,0,237,238,26,61,244,232,
33,3,212,99,15,58,32,216,69,200,53,35,70,68,144,94,32,53,192,16,202,0,232,247,
215,193,115,186,219,240,231,106,165,188,65,194,221,252,99,160,223,81,103,251,130,29,153,31,
201,13,200,235,10,194,122,73,192,29,220,2,196,234,45,208,195,71,76,170,225,6,63,15,
112,178,249,132,222,184,147,36,41,104,213,209,84,235,196,73,196,87,69,244,252,205,76,62,
179,159,167,26,148,190,217,20,209,32,77,49,245,253,86,135,115,144,95,225,56,214,110,26,
114,115,254,127,107,33,100,34,185,110,220,111,117,202,214,220,205,241,68,4,75,146,255,101,
220,255,106,118,252,196,76,150,13,67,232,88,38,130,244,40,234,79,255,96,191,180,57,214,
34,203,240,225,24,103,254,254,29,131,51,92,32,145,171,3,134,41,243,11,117,53,245,82,
108,18,0,130,142,70,64,161,27,195,236,164,239,70,14,255,100,159,202,68,217,219,235,185,
20,172,126,150,103,131,132,178,34,223,158,71,159,245,234,205,214,126,102,23,59,14,191,44,
64,42,187,103,211,78,4,145,211,218,17,31,21,197,88,210,237,166,224,186,75,130,190,245,
146,154,241,186,168,224,126,231,67,61,165,194,167,229,186,11,106,225,248,184,34,39,199,113,
209,84,212,247,97,56,98,3,123,31,128,222,26,137,73,196,123,148,158,82,205,151,128,154,
87,233,23,245,162,81,82,155,40,30,9,199,102,111,216,163,142,53,60,102,155,14,111,5,
234,220,46,196,204,167,159,1,209,197,102,128,1,31,151,186,154,46,144,59,121,122,51,115,
111,84,203,119,229,205,194,86,212,230,125,157,101,243,73,234,12,83,50,179,129,201,159,214,
37,96,165,161,112,152,83,255,24,66,185,126,172,197,125,130,88,104,87,121,104,34,30,0,
51,219,188,99,69,230,244,163,134,136,57,138,109,206,191,231,227,21,188,122,241,14,176,133,
117,140,18,41,210,147,209,63,211,47,43,166,27,171,139,115,189,145,21,27,190,186,98,4,
231,183,185,224,241,56,212,250,105,162,94,0,134,49,28,103,70,52,136,211,215,70,166,135,
1,119,236,201,117,176,203,128,166,144,100,125,205,74,220,183,38,145,159,117,153,142,149,203,
201,233,1,254,157,245,114,39,127,168,142,196,170,51,244,48,27,101,48,127,134,116,10,84,
152,251,184,200,175,137,163,84,86,57,172,16,196,168,162,147,182,235,194,202,148,184,40,37,
53,10,104,10,184,45,161,255,62,98,97,37,234,41,169,195,60,46,253,249,124,18,118,83,
215,169,49,81,46,130,210,62,146,193,42,194,150,158,152,247,176,92,61,49,47,137,133,29,
213,83,220,55,2,108,29,107,64,31,160,63,98,249,84,95,170,160,91,38,84,223,174,209,
53,76,201,172,198,150,7,47,76,130,102,22,232,161,243,223,163,119,82,245,54,240,74,232,
75,49,28,158,8,39,135,107,48,91,42,71,60,255,234,234,144,128,138,41,233,204,220,38,
80,196,4,156,61,27,168,87,50,173,168,234,199,87,17,18,248,92,219,114,27,160,63,43,
117,61,228,252,113,100,55,120,34,152,5,136,244,13,128,121,244,50,182,10,177,123,90,56,
54,184,148,85,84,94,189,131,13,53,8,239,37,162,23,206,92,252,36,218,182,182,88,152,
199,167,238,97,60,36,83,108,68,11,250,3,33,23,189,226,56,57,18,95,221,227,85,125,
244,73,117,230,70,146,105,3,98,207,114,144,19,68,40,199,248,134,216,160,25,25,91,13,
182,181,39,197,36,205,243,84,156,172,228,240,42,186,193,235,42,245,48,223,22,135,135,85,
69,156,222,213,45,1,147,18,189,140,208,27,16,134,74,3,89,7,138,184,118,113,236,107,
148,118,129,65,84,216,115,180,20,25,196,4,250,140,229,232,114,23,158,212,22,222,122,229,
214,103,22,214,141,140,180,140,131,144,40,220,129,81,11,63,87,205,101,106,201,240,186,41,
217,42,223,63,89,121,109,250,12,213,16,94,143,40,44,143,13,35,16,65,153,27,196,235,
42,100,112,212,181,135,236,253,56,155,91,128,61,146,169,141,53,112,57,19,42,192,27,176,
190,181,7,37,75,221,97,245,41,114,206,207,65,206,199,220,99,157,153,47,220,197,158,202,
179,28,142,49,30,159,215,134,17,80,32,39,18,196,32,218,80,163,184,202,221,29,79,108,
74,223,73,131,116,163,117,92,194,108,84,222,77,208,79,112,78,51,177,181,196,149,142,156,
31,199,5,109,45,56,59,31,21,207,49,2,19,12,207,54,4,4,72,246,97,245,242,58,
175,253,123,248,58,111,5,53,202,96,232,123,8,111,147,135,246,207,207,255,90,4,231,45,
44,98,241,223,6,204,86,246,71,58,46,211,110,198,241,42,146,122,81,174,70,174,235,170,
79,19,159,185,72,48,12,57,184,134,45,138,37,134,68,34,180,150,64,115,138,186,130,83,
159,71,198,137,254,10,84,96,22,198,41,248,185,232,179,219,44,123,77,74,128,151,142,223,
133,240,35,202,85,57,124,6,121,147,237,236,1,40,118,241,104,60,203,87,117,36,222,245,
146,59,79,143,199,101,159,195,72,124,23,190,52,124,231,28,171,112,220,248,200,254,107,88,
206,160,99,209,157,89,99,145,19,106,207,34,125,7,0,113,43,121,29,90,85,49,28,178,
208,246,85,184,31,97,140,17,15,128,218,141,94,124,221,14,199,160,186,126,242,41,178,82,
116,190,21,162,118,185,160,1,26,164,70,135,39,54,229,218,100,110,111,195,217,237,165,240,
120,73,16,12,102,75,148,207,46,6,175,82,18,52,106,64,251,238,232,2,242,198,254,181,
113,51,43,143,16,155,200,1,45,216,251,39,2,10,25,18,82,121,103,186,65,44,198,104,
160,22,40,61,98,229,74,208,70,139,223,253,6,186,155,184,249,138,45,176,160,234,205,14,
118,171,18,244,176,143,162,126,36,63,93,5,151,191,220,141,60,29,203,198,55,154,159,18,
115,4,73,140,125,81,246,191,63,114,161,249,19,107,123,237,255,44,182,41,15,58,174,103,
169,43,168,169,237,107,15,2,52,180,85,102,150,5,109,1,234,211,120,243,78,173,71,117,
204,15,113,79,179,31,195,26,127,43,143,94,125,123,130,4,86,53,241,204,39,90,1,243,
145,154,130,172,134,160,61,30,76,107,37,120,254,30,37,20,23,148,186,170,92,125,203,167,
15,213,208,218,30,139,41,37,160,138,70,76,226,6,8,101,7,181,6,9,98,35,206,170,
158,59,100,239,129,179,100,66,244,91,123,222,230,12,102,221,67,170,25,168,135,117,170,56,
101,27,83,18,190,189,35,144,165,81,168,106,27,135,54,80,81,203,227,104,147,178,172,17,
66,127,81,235,57,177,224,78,21,28,130,59,254,24,153,83,90,130,120,248,10,42,185,47,
10,180,70,140,207,73,159,44,31,174,40,73,253,94,92,167,212,111,150,12,12,57,79,72,
230,176,83,235,224,80,90,68,164,12,99,90,105,179,61,85,5,141,105,92,44,118,201,178,
149,168,233,238,61,10,73,199,207,57,30,196,183,131,21,35,72,80,200,221,138,138,66,82,
132,91,142,161,82,112,192,67,183,88,223,235,183,119,29,153,225,185,145,138,151,183,34,167,
28,207,19,181,124,102,0,16,18,170,166,41,180,136,226,60,109,6,212,9,20,207,79,145,
189,112,104,70,5,249,39,21,11,18,159,178,178,153,0,102,198,207,132,183,145,113,88,112,
66,226,81,81,205,46,205,17,211,83,187,34,207,121,201,240,30,133,225,24,25,101,159,60,
80,130,191,74,162,243,126,34,237,248,177,103,162,36,169,236,139,8,25,55,132,83,21,170,
244,179,68,223,247,10,59,189,232,56,160,150,71,136,147,115,89,174,253,213,3,185,198,51,
85,165,43,67,115,157,219,57,197,42,147,59,87,23,48,92,146,152,109,196,114,147,203,177,
180,249,47,237,102,45,83,238,224,147,250,28,123,152,188,24,56,100,60,159,223,217,82,176,
189,249,199,237,47,211,185,231,157,249,207,175,169,25,200,181,239,114,50,167,127,221,113,84,
223,143,103,116,238,92,38,240,144,64,92,120,240,176,129,160,67,159,192,83,114,12,172,75,
19,103,129,178,161,215,177,247,98,43,87,69,250,26,226,74,2,191,248,59,86,78,154,129,
45,196,126,61,250,176,147,77,82,71,60,148,222,174,209,21,227,30,74,15,43,54,255,17,
43,160,38,179,35,122,105,73,85,87,73,78,5,56,181,9,68,244,246,155,97,73,171,119,
144,124,18,6,167,110,137,169,90,70,33,20,245,92,93,116,23,243,195,152,112,19,114,216,
189,23,210,14,195,146,92,66,0,145,84,240,221,151,185,176,103,190,19,157,196,188,37,206,
246,160,252,232,127,68,71,99,129,230,143,31,167,124,147,32,242,15,97,2,189,43,238,40,
100,47,226,68,101,105,18,153,35,57,71,16,209,246,3,88,44,26,33,39,33,81,117,240,
31,187,220,97,186,2,110,26,111,114,97,159,217,41,230,31,164,232,13,83,143,170,112,213,
23,123,26,173,65,169,103,155,80,30,108,33,219,238,73,219,230,140,123,64,108,163,39,49,
42,216,41,74,203,166,123,145,197,9,213,200,41,30,40,178,56,253,220,89,68,195,50,139,
236,6,19,170,237,3,68,240,99,104,24,137,186,199,182,186,125,34,80,79,1,250,65,136,
138,8,233,246,19,6,246,214,154,35,203,178,82,35,38,88,145,222,189,68,158,169,111,45,
189,55,113,216,85,181,168,221,122,109,32,59,188,228,107,56,44,38,156,130,6,51,154,127,
103,10,95,234,128,15,213,191,126,181,237,81,2,205,163,165,233,128,178,86,191,82,203,188,
78,118,129,209,224,107,1,117,3,155,244,32,213,51,173,164,234,235,93,181,178,169,130,53,
252,227,143,159,195,217,241,127,96,235,144,125,136,84,85,201,215,9,168,17,184,106,250,4,
222,246,145,94,219,178,91,143,252,218,19,11,100,82,166,18,223,88,114,193,48,193,127,119,
138,147,148,189,80,65,229,192,151,50,249,141,188,212,226,135,134,239,113,7,175,123,244,199,
22,203,124,231,176,220,4,34,218,58,244,97,131,0,236,156,212,235,62,216,190,86,169,202,
174,8,2,253,181,78,168,153,251,64,198,21,178,141,196,244,19,38,8,1,84,148,219,188,
225,223,111,72,38,110,167,115,190,232,64,234,176,151,213,206,46,126,197,7,165,99,36,116,
83,222,63,41,208,101,118,27,38,105,2,98,137,132,10,3,155,39,165,95,49,195,247,200,
117,180,140,96,54,79,227,227,172,159,83,217,57,168,248,193,65,80,28,94,174,129,166,7,
139,179,145,254,180,133,26,230,51,132,91,48,80,205,137,185,70,69,218,205,222,170,113,58,
216,101,219,244,27,51,170,211,78,17,126,137,212,245,138,33,81,209,59,197,92,215,81,61,
125,7,90,213,126,114,82,86,46,192,177,167,236,158,93,19,73,139,69,45,50,142,70,17,
103,224,58,251,161,130,96,44,246,66,106,135,107,185,110,88,245,108,7,209,231,188,247,237,
228,149,112,242,147,16,238,207,71,110,192,220,67,167,222,61,39,54,193,24,24,0,255,88,
28,255,4,90,34,60,209,151,130,172,78,195,87,184,34,88,18,117,147,6,103,66,16,133,
148,50,138,54,216,210,22,78,189,55,90,169,164,76,81,165,50,248,25,135,171,72,47,172,
21,245,199,210,228,67,127,108,69,47,155,227,240,243,239,255,133,44,45,157,14,16,113,49,
130,118,37,89,44,159,216,171,102,87,239,244,161,62,212,89,197,50,22,60,26,146,186,131,
16,154,124,86,147,87,151,12,108,170,218,106,215,9,222,64,191,162,78,137,234,129,24,98,
228,134,230,25,32,209,240,33,115,41,125,31,42,207,241,8,88,188,157,3,111,197,232,176,
194,43,206,131,239,140,23,76,84,210,6,67,138,79,120,168,91,51,240,205,54,232,19,249,
133,169,184,201,75,168,40,128,72,126,76,169,33,231,49,103,184,236,143,154,126,77,145,180,
105,156,202,217,29,138,94,41,199,185,244,16,47,197,26,239,123,83,137,236,225,247,129,10,
134,99,115,139,218,221,203,209,171,30,78,222,45,173,114,44,244,180,86,34,185,181,72,96,
158,136,70,84,223,63,112,115,131,25,161,85,20,138,34,99,88,189,169,89,37,92,253,130,
160,116,96,123,224,53,147,244,181,219,168,64,170,131,122,154,16,43,119,191,122,62,55,208,
129,15,16,112,85,252,183,89,251,208,109,24,6,78,41,40,131,5,251,112,64,159,18,250,
183,198,250,222,135,16,245,195,7,234,215,37,76,160,116,63,61,116,252,190,201,207,39,175,
164,196,167,212,148,221,76,95,176,44,245,51,154,49,143,219,51,182,81,250,41,77,59,91,
47,153,54,187,143,7,107,220,193,231,148,45,106,99,107,120,180,61,187,80,223,195,180,130,
216,188,251,3,245,49,88,25,218,183,108,54,50,165,128,2,36,132,243,162,93,10,198,23,
106,30,205,213,134,143,22,103,184,30,145,51,50,200,21,110,0,247,123,149,73,136,244,62,
58,50,216,249,108,21,197,104,236,14,252,180,192,58,47,171,152,85,121,113,85,10,239,32,
29,34,36,119,63,254,218,139,38,200,117,91,106,73,195,191,181,184,93,50,8,172,125,114,
98,223,245,60,80,224,51,219,61,82,147,154,70,83,186,153,111,169,169,203,122,113,193,238,
236,208,156,131,203,217,19,38,61,99,11,20,237,92,141,176,58,151,4,250,154,49,126,72,
214,212,43,52,137,194,37,115,169,19,51,147,6,86,158,251,3,120,58,112,92,158,39,184,
111,45,29,200,52,143,18,215,198,248,133,39,29,160,61,189,38,28,71,11,102,194,99,52,
50,38,42,16,84,168,111,123,129,3,68,254,173,205,145,164,195,77,154,201,157,238,250,42,
33,198,24,172,0,101,172,35,135,194,150,163,80,17,215,120,221,136,209,132,204,73,155,113,
55,2,165,7,225,208,235,44,176,132,29,16,250,249,83,69,200,68,94,206,29,81,221,56,
54,50,166,79,254,177,247,93,115,122,99,137,5,23,4,216,152,255,13,138,121,93,92,36,
198,169,29,20,196,96,159,73,0,21,255,66,183,145,40,110,200,154,190,174,203,105,73,6,
237,143,192,93,134,39,78,239,89,147,10,197,160,134,205,52,6,203,207,88,142,141,10,174,
79,121,198,6,130,167,161,111,234,222,39,173,42,174,47,146,41,107,57,86,188,6,191,4,
10,129,216,36,199,171,208,173,51,105,42,221,50,49,153,8,170,25,176,75,160,59,50,38,
134,159,159,56,121,60,179,17,209,83,159,125,4,120,74,18,35,24,111,205,104,57,65,192,
224,37,152,233,134,84,8,243,241,191,188,114,77,182,68,177,254,63,106,134,112,180,200,75,
195,36,236,236,177,238,172,191,190,44,236,123,136,183,92,248,96,97,215,106,239,225,211,13,
103,64,176,219,21,52,234,226,15,15,60,63,189,220,10,43,139,219,91,214,86,83,162,8,
202,40,244,137,28,78,187,223,14,156,119,145,135,86,0,107,11,71,32,135,150,43,215,72,
7,223,75,37,67,73,154,63,170,160,129,8,190,185,50,81,76,214,221,206,74,130,23,57,
188,191,52,131,137,183,85,102,221,241,59,169,159,54,33,48,174,202,70,250,45,24,8,138,
112,168,222,59,240,159,148,164,74,194,53,167,164,245,174,187,207,210,159,235,228,235,80,191,
162,219,166,116,192,75,88,53,155,241,44,199,111,11,11,59,228,19,7,85,233,139,18,78,
74,178,253,235,175,175,4,22,138,104,0,45,245,63,22,169,114,3,151,112,16,134,12,14,
158,51,231,186,69,22,64,50,15,231,57,194,193,91,19,52,112,93,240,44,242,236,158,179,
100,40,169,103,234,179,74,39,125,80,113,116,123,180,50,196,109,226,196,171,146,185,140,134,
87,140,178,84,23,6,100,119,134,135,243,232,222,93,200,132,108,92,156,21,242,246,95,196,
156,51,92,201,119,33,220,63,165,240,44,156,197,114,167,115,85,248,41,254,100,167,178,22,
129,207,122,50,85,235,71,196,54,167,254,92,42,96,120,82,239,197,15,210,33,196,246,20,
115,247,51,77,156,107,44,209,117,247,76,135,220,153,198,68,49,40,162,212,117,243,120,139,
83,48,182,180,116,118,224,245,102,37,194,187,106,249,82,166,31,32,250,249,181,191,4,104,
176,5,110,96,83,167,183,231,164,127,243,211,37,65,120,37,93,93,172,255,24,176,57,212,
97,115,66,168,85,194,204,114,248,134,6,209,143,96,101,5,66,61,194,176,66,225,176,177,
134,0,85,234,25,24,118,221,244,57,131,202,249,100,7,76,125,39,207,192,15,34,192,189,
85,18,31,29,253,85,63,23,224,99,61,175,212,199,142,18,22,34,210,162,169,253,221,244,
148,237,161,32,59,1,97,28,128,212,52,107,103,20,130,115,87,11,184,115,78,249,112,237,
170,237,152,62,232,178,114,35,187,177,73,9,250,135,79,154,219,17,48,80,89,167,142,199,
105,26,27,88,166,132,24,150,118,205,236,12,209,98,35,234,48,72,9,41,28,46,211,59,
230,56,237,200,126,43,26,229,57,179,228,180,193,236,180,5,70,126,8,128,235,255,217,169,
14,26,230,126,45,155,7,134,185,118,42,79,173,51,208,167,114,53,72,194,36,49,17,21,
101,151,17,37,97,124,214,151,250,18,233,64,247,101,222,137,152,251,66,93,242,128,78,180,
241,60,195,104,73,106,88,175,26,166,43,94,229,252,133,212,64,112,165,148,254,65,117,132,
165,239,56,103,234,47,204,148,149,49,27,191,197,121,201,71,188,98,146,244,79,151,6,7,
159,128,19,130,11,218,231,153,239,64,118,215,26,159,221,210,68,86,147,45,142,206,138,228,
25,210,12,205,181,98,189,41,5,135,71,112,100,136,171,159,15,68,245,131,222,169,100,163,
39,174,149,242,44,204,65,102,51,29,201,202,189,15,122,198,16,58,224,148,43,10,91,8,
140,97,155,220,75,192,57,190,21,49,178,62,95,187,190,133,1,169,88,80,163,154,230,28,
246,109,244,208,145,147,243,197,173,156,88,51,3,151,204,184,169,221,156,65,178,79,88,229,
49,103,187,156,244,12,19,47,219,70,131,87,180,52,12,95,19,129,191,149,240,163,65,115,
246,144,222,82,250,32,122,232,217,139,156,60,220,11,254,72,152,101,191,130,65,241,64,38,
89,183,71,154,137,16,105,198,116,190,199,253,45,101,11,72,77,202,143,39,40,226,203,147,
8,131,28,137,249,143,63,217,86,96,162,211,87,33,182,172,19,181,211,162,131,73,96,171,
190,124,59,29,209,201,198,80,97,67,120,47,241,199,47,42,79,175,43,115,50,250,216,144,
99,9,135,110,120,218,12,77,203,115,55,71,154,195,69,106,67,169,25,176,181,170,124,111,
191,218,53,159,123,86,69,199,71,4,77,19,26,116,102,84,76,41,111,235,13,14,190,182,
237,118,246,187,34,98,71,245,255,191,243,10,125,116,234,75,223,222,131,84,188,153,153,34,
85,132,114,138,181,200,108,131,142,216,52,64,213,71,11,3,18,40,87,201,33,157,93,87,
172,206,32,135,181,99,94,62,109,35,251,82,72,136,174,151,250,79,130,25,98,148,116,119,
67,204,143,222,125,85,206,65,189,106,12,96,14,75,138,125,11,187,152,122,39,254,143,221,
211,220,53,55,232,189,167,52,0,104,176,21,193,175,24,31,160,45,38,8,190,242,15,181,
182,47,151,5,219,60,224,236,19,141,216,39,93,25,162,45,4,58,224,2,24,55,240,48,
93,178,206,100,156,186,29,112,20,205,152,110,48,133,80,149,34,118,76,163,74,53,206,40,
175,80,240,204,135,11,241,12,102,51,33,251,174,178,86,191,142,33,232,134,111,33,62,180,
33,115,181,54,153,235,114,126,242,32,29,240,165,205,117,15,91,53,119,14,122,217,52,135,
171,144,147,109,181,19,110,165,49,67,195,32,29,219,16,94,99,201,235,251,83,148,108,243,
150,246,162,72,215,113,177,94,139,38,130,17,119,212,125,97,137,78,151,140,110,90,22,137,
143,64,156,218,151,93,110,27,23,146,73,237,182,169,73,198,70,156,250,51,10,110,61,32,
240,213,177,244,5,146,25,113,225,13,196,94,9,84,213,164,172,132,129,164,133,133,253,174,
148,187,134,163,76,35,212,60,131,189,212,186,216,46,131,152,138,187,156,96,46,1,21,219,
195,238,71,237,70,249,118,3,79,85,145,79,167,191,103,154,75,8,4,211,240,208,157,217,
219,240,86,222,128,153,252,3,217,248,41,56,126,253,7,102,93,112,54,200,20,233,150,15,
192,32,193,196,201,236,247,91,200,30,229,203,121,250,221,180,246,74,138,31,7,155,116,5,
255,103,225,106,137,8,210,101,20,70,51,17,185,26,93,159,243,141,18,93,154,107,244,142,
250,101,165,190,31,145,46,233,175,4,124,131,17,52,43,211,86,86,246,230,197,6,102,55,
178,159,68,218,46,152,134,150,56,54,177,77,96,58,181,148,29,184,192,94,238,13,12,23,
89,82,42,2,237,21,254,129,148,146,249,136,20,51,107,19,113,105,245,97,213,164,63,51,
88,153,125,87,35,98,183,193,250,68,104,252,175,222,106,232,52,210,41,233,184,47,126,27,
2,42,220,37,47,196,21,235,103,226,75,240,16,195,51,56,31,83,159,251,135,209,180,213,
218,224,136,232,172,39,107,156,159,153,247,69,20,183,19,67,37,163,34,203,158,163,240,252,
110,96,132,246,185,111,171,111,95,116,101,222,163,12,101,1,250,243,79,199,122,11,69,175,
70,169,250,24,117,188,144,238,50,55,163,196,222,31,92,19,112,252,124,65,51,230,146,241,
82,18,204,151,207,163,95,14,127,223,173,26,240,175,9,134,249,121,172,188,108,118,198,84,
77,251,11,192,207,87,105,53,254,83,216,136,65,11,117,165,13,146,120,211,0,239,21,211,
21,128,97,23,196,179,22,184,32,107,255,224,165,239,65,154,142,87,113,152,111,207,29,242,
116,212,195,2,78,185,9,84,195,218,153,166,64,215,78,168,219,122,138,1,134,44,189,230,
250,150,154,40,187,147,46,46,35,8,108,109,112,170,34,46,128,141,59,0,156,226,8,100,
87,229,235,160,136,212,43,161,248,6,211,127,169,163,68,220,234,40,62,66,100,60,3,254,
255,252,2,133,51,43,212,21,167,190,244,0,207,236,214,76,47,192,214,196,247,222,208,174,
124,66,64,7,219,111,11,144,27,81,232,94,93,78,71,101,202,154,241,91,13,63,21,174,
7,246,220,255,180,101,40,58,53,71,181,155,128,222,166,39,149,15,214,47,26,55,202,215,
69,73,84,140,226,167,223,143,140,128,100,247,199,164,66,134,30,97,42,174,83,168,51,21,
226,124,51,34,145,94,243,17,20,208,221,160,145,74,172,15,53,79,191,188,87,3,54,181,
23,188,165,190,13,1,83,229,156,47,12,90,77,50,31,7,224,43,121,225,112,211,147,94,
173,17,228,62,32,87,95,228,192,23,113,175,116,31,126,96,113,56,42,81,129,124,66,27,
153,176,101,96,253,255,111,6,12,6,134,95,171,158,172,121,49,159,22,103,153,205,248,91,
53,166,173,193,197,97,72,149,231,50,48,141,242,238,149,50,113,30,254,107,56,144,199,22,
144,148,139,120,68,92,160,190,150,251,1,182,191,161,139,107,124,65,123,224,127,140,131,190,
113,40,43,192,70,187,253,11,214,50,153,102,51,145,206,153,27,214,251,249,146,9,217,191,
140,4,225,168,186,24,248,210,47,239,88,249,79,139,199,11,41,164,110,155,148,21,34,246,
254,226,184,97,223,49,82,172,147,5,198,152,117,108,134,120,145,163,159,213,26,147,229,81,
34,116,85,180,4,26,11,15,114,173,169,45,202,251,255,212,48,126,241,101,135,70,139,94,
83,86,201,189,21,104,242,129,54,243,200,12,146,224,110,175,201,249,163,224,88,209,31,244,
111,49,131,216,219,121,58,170,134,77,189,199,80,115,58,74,39,159,155,52,108,132,203,120,
192,63,113,217,227,204,162,208,215,157,17,130,97,6,243,130,247,78,163,70,139,168,52,244,
128,71,249,189,196,11,145,120,19,116,131,12,49,106,241,39,40,242,164,5,95,43,185,17,
17,194,168,252,114,87,203,163,202,223,47,10,141,164,6,121,150,120,18,124,14,75,148,246,
16,117,206,96,183,39,156,230,97,83,11,17,173,56,53,123,154,223,47,0,194,38,205,5,
255,250,235,149,149,74,177,83,86,82,13,63,9,229,203,44,67,135,210,113,140,78,1,183,
225,6,236,76,141,0,219,141,77,131,116,201,30,77,35,67,51,68,57,134,122,245,198,19,
167,129,206,69,5,69,234,171,129,26,71,255,168,153,78,206,25,213,212,220,215,10,171,67,
124,177,195,147,180,145,205,174,67,1,228,251,192,57,190,147,185,55,163,251,96,47,46,145,
102,83,84,124,84,59,141,114,3,102,198,96,242,143,199,167,37,150,144,136,140,88,79,124,
4,121,30,152,102,155,232,66,239,204,115,234,67,94,233,247,7,13,236,59,134,193,36,39,
32,35,178,208,112,51,56,3,159,252,212,123,203,138,107,105,20,251,162,8,115,80,93,35,
122,173,217,31,206,151,88,140,118,96,145,220,205,116,206,246,125,128,157,92,142,3,209,4,
170,221,190,78,140,94,125,202,140,91,246,138,99,51,26,251,244,103,201,14,73,233,252,47,
45,233,186,26,166,148,204,201,185,196,190,198,122,229,120,226,243,230,195,148,148,196,161,51,
171,103,38,140,42,129,219,250,46,87,64,74,219,3,27,89,105,216,225,2,173,20,138,201,
111,243,149,167,184,4,106,87,92,189,130,134,217,235,98,210,201,84,193,82,185,227,123,246,
186,14,51,135,155,100,34,234,88,105,167,231,134,233,212,199,133,56,177,88,67,22,235,167,
131,56,138,44,155,75,180,220,74,144,64,33,86,225,11,194,143,90,143,254,34,153,219,201,
253,35,93,229,85,216,161,17,167,112,48,4,229,205,48,118,254,100,228,186,225,210,204,100,
31,40,92,20,235,51,27,251,251,226,124,207,248,58,131,35,58,112,10,96,185,38,134,24,
244,155,191,66,139,176,60,202,201,193,145,130,158,151,95,171,92,199,136,55,5,96,45,68,
244,91,147,69,222,143,191,91,246,190,5,132,101,205,79,23,89,159,166,148,42,229,7,29,
245,169,95,59,17,45,39,220,164,216,231,17,211,35,162,97,39,249,71,44,144,244,75,50,
5,42,158,179,247,185,109,10,95,7,173,19,72,164,40,131,95,59,177,35,133,6,63,201,
149,206,17,54,161,118,21,233,208,79,12,180,179,187,8,29,168,71,17,0,74,243,70,215,
178,124,26,42,194,55,120,213,203,95,67,233,132,225,67,230,152,180,60,248,25,110,165,223,
15,203,49,250,29,199,173,60,7,57,187,216,53,67,181,13,106,28,149,109,194,97,14,176,
238,242,39,124,248,108,25,196,12,156,201,60,173,92,94,188,99,87,30,203,113,142,154,168,
215,98,94,239,86,176,100,175,25,57,58,57,207,178,155,232,147,170,111,12,57,206,9,243,
231,111,149,52,5,234,173,113,243,58,38,228,60,0,196,251,32,165,208,92,179,139,64,177,
230,185,156,3,109,138,89,153,44,156,51,24,98,203,162,231,103,176,163,95,250,72,203,222,
110,171,204,129,119,97,8,178,21,83,232,98,73,107,223,165,242,207,213,207,121,30,11,50,
26,29,76,165,143,118,12,133,122,96,135,175,94,150,72,226,149,91,157,168,71,169,114,153,
157,139,105,125,26,119,203,219,2,132,146,104,40,103,13,104,215,174,16,51,38,49,180,8,
171,80,132,47,89,99,43,35,168,7,236,6,96,27,220,32,66,0,33,201,171,194,122,153,
18,43,138,190,10,222,42,89,119,42,87,119,143,109,24,159,92,165,182,41,179,246,129,172,
3,32,141,126,84,68,251,249,11,86,79,18,41,111,181,221,231,149,27,143,107,63,152,28,
88,174,27,89,143,81,242,136,145,255,239,49,153,130,229,99,224,166,118,225,40,107,180,85,
157,32,106,69,133,165,53,21,178,60,68,25,158,249,90,78,217,143,184,109,71,94,87,176,
184,218,65,219,139,7,231,231,82,249,251,46,100,80,140,97,181,64,82,213,253,171,22,65,
214,203,135,96,143,36,126,15,4,89,230,91,53,101,35,88,29,30,113,128,182,25,127,248,
24,122,202,107,114,121,93,83,50,153,31,212,41,206,22,222,102,98,113,191,239,247,118,249,
237,83,25,51,18,185,27,180,212,197,68,37,10,242,97,105,192,141,118,226,254,15,126,189,
138,221,42,11,101,204,204,62,24,161,165,4,189,78,182,172,40,134,205,104,143,148,249,27,
161,222,142,111,26,115,167,16,100,196,28,243,61,66,218,207,20,85,134,41,17,131,104,134,
240,86,69,216,127,96,49,130,242,105,210,29,115,139,117,245,2,117,98,200,226,81,24,103,
88,84,203,62,220,37,10,35,89,14,217,108,5,53,76,123,85,217,15,1,51,91,229,162,
117,207,144,196,97,208,245,105,65,32,218,60,30,168,165,223,7,187,112,185,156,27,206,243,
161,121,192,203,118,110,197,1,209,118,158,99,69,173,183,27,126,221,187,215,7,186,192,179,
9,151,196,9,166,102,101,215,35,85,86,35,176,157,69,210,94,192,253,191,181,141,42,222,
141,20,249,226,230,215,45,6,208,177,20,95,44,248,105,41,71,105,81,62,230,192,141,29,
126,139,49,202,80,231,114,230,116,222,180,130,212,145,58,40,84,219,120,10,93,155,97,87,
186,184,41,65,230,37,81,20,98,237,244,224,4,72,33,223,139,4,13,123,91,166,37,91,
67,221,77,162,155,203,84,204,47,164,204,169,167,49,208,156,153,198,71,194,160,153,35,130,
160,7,137,209,52,210,77,144,87,49,43,245,8,48,79,213,231,40,120,17,91,115,134,141,
175,61,60,247,92,178,81,91,79,119,251,0,1,183,35,202,188,152,233,193,255,67,166,146,
175,53,88,102,133,126,177,60,138,98,59,25,53,3,99,142,80,195,1,72,97,79,197,24,
14,157,182,124,156,141,190,237,46,12,234,239,137,56,164,54,202,50,92,12,149,35,50,30,
211,50,109,124,181,239,172,37,186,177,166,43,5,99,210,223,165,14,203,243,5,90,194,206,
99,183,148,27,238,229,179,141,157,216,196,151,136,76,74,219,253,100,227,42,104,147,180,115,
137,179,225,237,4,175,238,46,49,165,212,130,212,246,176,145,200,178,246,11,101,107,61,104,
115,93,221,144,203,156,22,45,41,111,226,84,229,10,204,227,167,175,155,98,13,153,220,60,
49,37,187,87,47,171,53,10,72,143,247,102,232,5,24,163,15,216,203,243,185,193,238,195,
134,241,8,156,61,39,28,70,106,7,111,16,68,35,158,111,148,237,188,92,175,88,67,200,
187,92,92,55,11,0,128,47,32,10,113,188,36,235,99,254,112,95,144,243,112,164,135,90,
101,93,121,117,123,119,137,191,252,205,36,226,185,40,33,35,47,53,79,163,203,224,16,229,
144,55,211,7,180,199,87,212,255,234,224,212,165,22,204,205,23,135,135,57,233,135,146,16,
174,159,75,224,14,223,52,61,183,59,116,242,32,93,248,182,35,250,1,111,37,109,195,179,
135,240,243,58,166,188,223,79,19,21,146,76,148,4,244,222,200,130,95,82,111,55,168,78,
47,29,143,131,1,252,186,220,145,75,75,41,84,133,249,53,62,91,230,75,47,176,22,109,
248,15,216,150,139,234,40,67,87,155,229,49,197,164,223,224,115,81,231,233,205,94,197,170,
23,171,113,38,127,76,9,203,35,114,209,21,55,53,197,54,126,36,27,254,186,247,156,255,
102,231,235,25,18,144,25,234,107,185,32,48,202,246,60,209,236,218,189,52,147,134,132,109,
107,29,197,241,51,8,79,248,17,174,23,227,44,172,233,64,119,134,189,135,154,208,132,217,
126,3,29,62,138,241,150,226,197,134,99,13,24,44,105,221,184,99,132,198,6,225,28,45,
249,126,30,90,205,78,11,79,51,80,41,49,73,238,27,84,76,52,169,151,233,237,47,22,
23,115,73,166,164,250,13,125,223,222,92,55,111,179,176,136,11,130,174,238,122,237,71,104,
145,61,37,143,95,234,123,55,202,248,210,110,88,57,161,83,232,67,170,100,19,204,135,86,
46,76,59,35,251,191,161,15,216,148,100,28,50,116,11,190,155,189,205,14,26,214,50,215,
227,227,208,129,18,224,186,21,31,25,197,26,106,195,84,17,127,207,33,69,101,163,65,76,
186,25,68,42,58,208,228,99,131,173,123,58,99,16,178,251,96,219,224,75,216,181,20,61,
175,118,154,225,69,9,121,13,138,27,245,135,38,69,137,201,162,21,230,101,89,9,8,171,
82,4,252,35,35,164,246,106,102,16,65,4,244,18,36,156,247,92,178,84,28,79,134,182,
58,55,203,59,24,84,39,74,96,152,6,106,213,11,118,204,121,137,146,75,24,68,78,57,
29,130,37,229,253,158,234,232,161,23,197,240,239,4,62,104,137,101,135,34,107,177,12,134,
28,91,113,158,133,221,152,93,26,138,2,84,228,114,71,222,177,221,95,172,240,92,108,64,
3,165,203,236,80,28,197,29,71,189,128,25,84,252,14,27,93,117,229,107,145,206,212,224,
190,177,202,70,91,97,216,37,162,95,65,229,82,225,226,152,153,88,215,65,85,246,139,79,
161,229,23,166,158,223,6,68,250,42,149,106,167,191,238,35,23,156,197,71,124,77,121,51,
214,179,89,64,47,187,38,206,60,53,237,119,156,96,109,65,184,18,137,70,201,10,9,164,
55,111,30,188,55,78,98,13,104,87,228,105,146,229,14,42,192,103,109,231,33,153,217,88,
49,214,117,57,118,178,189,201,145,37,139,116,246,96,246,42,177,132,206,196,249,42,203,117,
213,244,231,218,64,175,71,148,120,208,166,114,28,239,102,248,223,80,139,65,183,52,37,109,
157,205,239,32,255,171,26,212,48,203,194,168,79,224,137,176,113,45,34,75,23,121,187,16,
17,90,97,9,137,136,143,97,137,202,138,131,112,127,73,39,17,251,101,42,167,202,126,114,
221,215,150,73,181,54,31,12,142,19,118,235,152,214,119,81,42,116,63,149,7,203,50,166,
18,95,124,111,49,74,150,136,189,88,61,176,51,207,75,71,81,47,193,137,36,5,171,234,
165,176,26,25,250,116,13,190,32,174,106,176,58,59,209,9,58,242,106,224,155,147,169,76,
34,18,73,236,47,152,114,222,105,160,209,141,154,74,142,10,39,236,99,217,123,70,89,147,
151,27,58,164,4,248,30,245,190,164,239,20,158,239,29,236,182,33,105,78,123,142,170,229,
164,110,7,163,173,224,145,11,16,135,232,210,42,127,74,214,50,96,42,61,140,59,163,18,
221,133,132,200,224,24,238,23,248,119,137,186,113,14,189,204,147,103,167,197,94,139,184,196,
15,176,95,6,70,60,42,57,248,155,169,242,62,128,38,8,64,108,53,109,68,135,115,36,
220,72,240,227,67,200,80,52,141,128,143,68,123,199,50,220,131,219,122,175,220,243,211,80,
135,137,15,108,218,6,93,110,141,9,140,236,54,120,202,248,137,235,153,249,140,253,236,119,
83,201,132,152,120,120,144,210,62,154,4,64,46,149,252,251,201,63,167,104,37,233,219,13,
134,174,249,15,114,107,82,116,178,167,137,238,147,61,186,2,34,72,197,4,118,31,215,87,
251,27,58,187,254,168,201,118,188,106,79,33,248,49,125,91,243,117,212,176,240,149,68,228,
150,7,13,160,111,107,168,19,113,41,127,136,211,224,164,179,37,213,154,196,121,31,206,58,
64,50,203,23,254,4,157,146,156,81,108,120,44,2,77,178,71,236,131,80,35,176,137,253,
5,191,246,178,183,196,22,96,181,2,242,31,2,162,24,70,59,143,46,143,218,217,113,219,
28,150,34,134,156,105,100,104,140,234,26,43,131,108,205,154,241,43,170,144,87,93,154,156,
36,167,141,131,223,244,52,133,18,37,22,158,135,66,193,152,217,183,98,167,118,199,69,227,
8,126,143,161,254,213,208,86,42,143,189,225,1,68,118,72,207,230,101,55,152,118,100,223,
178,226,217,85,234,116,139,193,207,0,127,209,10,31,46,72,228,88,54,43,73,81,58,50,
239,10,152,151,214,68,203,189,231,162,188,44,197,164,87,148,201,50,184,240,184,184,189,97,
126,165,23,208,55,189,183,220,99,84,80,137,44,165,133,146,71,109,79,173,233,41,11,91,
147,209,171,46,
};

/* full: 125657 bytes */
static const uint8_t lva_full[125657] = {
76,86,65,49,1,32,64,1,240,0,30,0,125,0,32,0,4,15,8,1,217,234,1,0,
0,0,0,0,105,1,50,223,44,31,30,255,73,50,48,255,90,63,65,255,66,94,28,255,
44,70,118,255,101,76,81,255,96,86,106,255,116,87,92,255,85,129,48,255,48,140,64,255,
133,102,110,255,103,108,133,255,61,170,86,255,116,123,162,255,113,166,131,255,61,145,227,255,
63,200,120,255,114,148,190,255,160,155,171,255,216,162,142,255,126,182,207,255,211,169,163,255,
226,169,159,255,211,180,184,255,232,177,171,255,207,189,200,255,92,232,238,255,226,189,196,255,
167,204,225,255,213,204,221,255,139,254,251,255,198,227,250,255,197,78,236,157,239,98,162,190,
243,168,5,13,81,40,182,80,172,107,139,219,247,191,75,61,151,242,189,202,51,127,147,73,
64,107,63,219,221,109,187,204,238,40,17,4,171,240,48,51,153,76,254,247,191,169,60,191,
45,3,235,208,161,118,109,255,104,117,145,69,22,249,7,229,233,233,201,234,87,149,255,189,
143,137,195,243,0,28,4,12,14,168,29,75,11,28,36,109,248,121,145,69,22,249,150,200,
35,193,69,211,252,118,114,129,137,200,62,35,204,63,180,8,81,187,40,45,33,177,125,124,
68,5,36,146,46,178,200,34,95,135,116,57,247,116,241,27,99,239,221,76,28,114,17,22,
26,30,182,86,145,131,237,1,20,190,200,5,137,139,44,242,89,217,39,250,180,200,127,97,
162,196,12,159,127,130,32,250,208,78,68,159,249,153,2,136,145,135,176,105,143,28,60,24,
93,100,145,69,254,46,0,73,159,22,254,93,151,31,63,224,127,80,149,57,38,254,156,8,
179,49,182,134,17,30,95,97,17,245,231,241,199,225,241,124,58,30,94,225,225,245,245,245,
172,63,204,1,126,25,88,183,96,114,17,149,186,175,235,154,151,234,71,239,107,95,186,170,
210,149,30,99,47,109,127,248,231,251,39,178,96,157,89,253,100,125,219,69,222,201,63,11,
190,43,114,27,19,223,16,0,161,242,17,229,124,126,249,1,104,124,65,62,226,58,60,201,
143,240,240,2,120,60,31,23,68,254,3,232,171,73,107,231,107,87,22,181,111,92,93,87,
69,93,22,197,170,40,87,5,112,208,185,170,41,80,203,170,105,219,174,7,175,3,255,65,
112,186,235,240,12,193,174,186,174,239,15,240,90,18,142,57,124,87,30,206,199,244,46,182,
23,185,12,191,148,132,239,151,15,97,226,12,36,153,145,252,124,62,62,61,190,190,160,30,
30,95,79,11,19,191,27,0,153,129,190,68,171,15,254,215,222,151,133,3,232,213,34,69,
89,22,0,65,87,3,11,61,72,89,86,45,50,177,170,88,33,34,141,218,210,115,215,84,
45,62,66,179,18,237,193,225,24,224,97,24,79,135,97,28,71,137,142,61,29,224,156,63,
38,118,212,4,47,191,189,15,246,233,178,93,119,189,157,246,227,38,78,111,18,3,92,252,
223,91,24,248,227,35,229,247,48,81,121,200,10,60,124,82,69,62,46,242,229,197,3,7,
61,252,247,104,11,122,176,2,157,243,248,175,244,174,44,161,81,2,6,65,202,18,217,88,
192,35,53,224,161,170,202,194,215,85,227,235,186,1,130,2,47,125,13,48,68,99,17,241,
215,32,29,133,133,125,85,131,86,109,143,28,68,237,81,177,117,58,60,225,195,248,58,158,
224,236,122,213,139,3,25,121,58,48,101,158,158,166,204,185,210,126,90,204,175,47,228,4,
255,102,249,125,118,98,84,228,32,250,204,164,135,133,137,95,223,50,116,196,67,248,239,17,
134,96,248,121,52,17,193,18,172,193,76,172,125,213,52,53,24,122,53,128,14,158,122,120,
116,212,39,7,25,12,136,180,162,240,190,130,135,22,104,57,180,174,128,237,58,15,15,240,
106,235,240,205,85,11,182,98,181,234,154,205,166,109,55,40,252,8,178,90,173,54,35,112,
176,1,221,116,160,21,44,28,15,79,120,146,189,190,158,64,199,227,130,141,239,25,11,124,
79,76,240,147,50,241,76,10,72,132,123,247,35,42,134,18,151,112,226,87,246,145,89,107,
143,198,33,217,132,5,19,17,88,136,10,43,80,145,131,181,81,192,224,208,143,237,102,28,
54,27,120,218,116,125,91,110,54,77,5,136,131,231,13,208,17,108,70,8,56,150,180,51,
231,0,165,27,176,19,27,160,35,249,214,200,193,2,180,170,54,248,18,144,114,124,221,108,
206,164,77,59,160,169,136,246,34,162,114,68,33,159,26,30,250,3,216,147,16,147,92,152,
242,125,152,248,39,228,131,153,248,74,253,45,224,45,115,31,203,249,7,60,253,64,211,240,
16,18,4,22,249,202,60,100,43,209,129,165,7,90,123,122,46,49,130,232,69,209,126,4,
168,145,157,136,182,95,93,183,99,183,217,244,168,0,196,30,192,8,120,35,123,111,179,2,
202,53,109,69,30,54,120,219,142,158,29,186,219,192,71,124,5,152,91,150,27,12,59,2,
59,129,133,155,123,180,21,27,118,178,219,123,176,66,239,239,239,155,14,160,139,137,97,13,
218,165,240,127,132,1,166,67,139,64,5,134,2,69,17,138,61,104,5,120,108,155,186,183,
87,219,2,204,79,22,27,156,201,141,249,211,114,3,19,179,60,28,109,179,45,248,252,147,
243,111,192,26,124,129,116,28,184,63,31,158,0,131,79,199,31,79,127,42,220,189,200,159,
101,162,103,114,145,183,92,224,115,1,129,68,80,71,10,43,49,86,8,100,68,99,146,92,
235,182,31,251,166,239,33,13,7,8,10,237,170,196,190,150,10,3,145,96,107,2,245,160,
243,25,194,141,204,70,232,146,174,192,122,68,117,37,26,145,155,169,0,8,241,129,117,131,
104,108,239,161,199,26,94,70,197,69,238,193,110,89,91,106,163,243,46,47,0,8,91,228,
35,12,190,2,93,24,249,171,249,125,89,160,239,173,246,103,151,75,227,157,121,248,10,11,
38,111,119,60,194,143,70,249,13,195,241,48,12,135,67,135,10,153,19,75,6,226,191,208,
167,18,213,149,224,42,59,76,180,65,5,48,130,53,39,93,40,69,41,61,43,100,228,201,
107,142,205,192,82,94,163,62,105,88,68,6,98,255,11,69,16,193,73,118,13,102,232,128,
137,88,138,83,125,171,32,7,55,170,27,134,34,224,17,180,235,176,213,41,32,137,148,10,
204,46,52,123,98,228,35,49,178,251,230,140,180,140,82,195,44,239,189,200,59,116,191,14,
205,126,31,19,243,1,124,83,57,60,146,14,172,139,252,19,76,116,143,79,181,39,215,185,
70,55,153,109,60,207,160,43,152,118,171,85,137,15,43,200,67,92,81,46,34,25,146,132,
74,118,144,29,27,153,240,110,76,202,241,24,154,172,49,146,184,1,179,113,3,187,4,219,
176,216,188,95,216,94,180,140,84,193,22,146,239,158,180,105,159,239,219,121,233,226,34,49,
242,81,244,240,245,160,247,165,140,178,175,194,68,190,129,178,78,129,56,88,30,118,195,50,
194,249,95,232,104,6,45,49,7,17,208,88,170,209,23,140,63,224,32,51,177,144,21,232,
88,187,24,30,20,6,34,76,145,129,162,200,68,90,116,14,252,100,84,136,26,150,229,187,
96,72,145,73,138,78,38,2,62,55,174,133,253,225,135,98,155,17,2,141,160,27,34,100,
47,154,81,81,255,129,165,136,73,145,172,253,223,229,219,172,47,154,154,110,11,255,126,23,
19,235,196,78,108,83,59,113,136,138,254,51,212,73,36,61,208,243,34,143,95,100,12,172,
205,218,75,36,41,123,55,125,107,89,2,18,131,50,246,2,16,29,211,81,24,88,138,29,
232,56,150,232,4,124,181,176,208,44,98,214,14,161,177,148,216,161,3,150,185,98,69,176,
43,48,148,88,176,205,73,237,194,32,175,16,59,20,30,80,145,115,27,56,85,55,45,107,
96,94,143,165,61,251,158,239,239,93,176,4,225,156,61,160,226,2,156,211,31,237,43,79,
25,182,112,235,147,50,239,255,77,124,99,99,250,13,81,41,139,236,64,58,176,46,56,249,
162,252,147,124,228,9,0,243,74,81,200,58,31,85,76,192,160,19,225,212,68,150,154,161,
103,120,167,150,96,24,199,2,195,250,54,240,176,98,173,203,205,138,136,7,70,30,98,15,
240,87,172,196,222,3,32,86,185,209,23,216,23,173,64,100,31,228,118,23,162,196,61,102,
223,212,17,230,254,21,98,95,43,122,16,246,29,102,24,104,226,105,97,124,196,226,138,126,
63,95,184,187,198,64,42,6,166,252,27,72,23,164,124,209,58,40,146,234,52,29,87,22,
135,190,113,116,16,216,231,162,206,51,16,109,61,231,93,136,253,69,33,234,249,224,3,171,
180,172,0,161,186,229,6,183,160,251,164,216,180,21,160,172,42,86,192,71,96,31,188,176,
169,232,1,241,168,220,195,135,138,44,192,216,97,179,18,107,113,35,73,138,100,33,54,93,
67,10,137,53,176,83,60,6,28,16,26,124,108,178,17,155,182,101,197,4,29,235,247,64,
75,89,216,31,88,131,45,199,253,13,11,68,254,53,38,182,212,113,76,221,200,166,66,162,
240,176,67,237,237,120,251,5,144,223,48,58,8,224,3,117,181,4,254,196,19,22,37,28,
122,171,150,127,137,61,232,181,133,60,170,27,225,162,226,40,72,83,151,43,232,90,46,49,
223,26,82,177,27,116,135,209,229,117,240,0,171,216,62,132,80,98,177,225,220,27,181,7,
75,178,31,97,165,88,138,5,199,14,139,13,140,122,169,104,228,11,31,185,85,32,183,244,
33,48,21,8,72,201,249,145,252,113,218,206,104,171,44,84,85,155,240,119,140,157,93,228,
211,50,113,72,140,68,201,171,137,100,132,33,87,96,40,170,30,150,122,136,223,176,223,184,
92,193,255,194,3,90,168,87,68,204,195,162,180,118,34,243,209,154,132,62,247,139,167,78,
114,109,120,216,122,34,82,143,41,131,52,176,15,90,138,194,138,94,64,203,173,41,11,104,
58,45,2,33,182,96,1,177,196,85,37,29,207,204,199,130,189,235,205,74,198,247,225,24,
22,24,225,2,36,108,106,28,231,130,195,7,27,58,56,59,234,85,133,255,241,152,152,51,
94,225,24,195,186,105,242,206,20,28,223,66,249,137,253,211,83,219,95,237,219,88,24,249,
237,237,68,190,87,14,177,203,100,16,70,90,66,118,11,19,191,180,21,88,192,67,1,79,
171,218,4,229,56,55,134,251,38,36,115,166,12,233,132,101,232,35,246,76,68,227,27,103,
92,244,115,104,244,50,246,57,80,180,161,26,15,94,76,73,170,239,208,240,80,189,90,22,
172,96,78,34,230,38,54,21,175,193,207,84,85,210,64,152,82,2,99,195,68,133,215,241,
17,23,112,153,214,33,9,195,27,236,246,141,60,178,15,173,207,148,179,173,58,63,244,111,
182,222,212,211,63,152,171,247,125,115,107,144,133,226,210,96,229,17,211,143,76,140,204,102,
94,57,200,28,2,170,139,124,78,15,24,254,23,143,96,233,161,255,169,189,17,101,145,244,
208,174,138,194,228,11,34,27,139,149,97,34,115,145,99,135,28,63,76,204,196,58,60,215,
129,147,33,145,166,174,53,151,198,172,165,149,145,142,252,80,17,35,105,236,10,213,10,99,
251,144,199,50,195,75,53,15,109,22,186,53,218,86,192,233,26,89,170,43,105,7,12,74,
139,247,23,57,40,194,49,197,68,160,63,230,128,29,51,218,21,243,100,226,139,243,140,252,
241,203,53,249,22,249,100,76,156,158,38,100,47,234,184,209,36,213,166,227,128,226,194,196,
79,149,47,13,99,234,28,213,100,213,252,151,66,227,128,148,255,130,99,69,212,243,165,186,
92,133,230,81,107,213,174,76,146,215,108,60,145,172,70,142,35,58,101,165,183,253,204,62,
4,17,213,142,244,1,146,106,61,70,187,177,174,205,123,107,177,64,105,151,202,94,199,78,
175,175,164,9,91,105,93,69,102,104,21,168,104,56,40,110,119,242,92,69,130,42,77,197,
146,228,87,91,217,111,197,65,206,182,87,79,30,189,105,147,180,216,219,188,156,11,136,252,
241,148,141,255,248,12,227,116,23,185,157,137,129,133,145,141,9,38,145,131,45,41,140,163,
111,187,133,137,127,126,44,49,23,167,174,185,132,2,244,11,23,26,240,243,84,152,48,116,
253,214,156,248,28,44,54,87,243,32,226,208,75,92,123,169,167,224,98,71,50,239,45,88,
134,43,203,195,85,161,190,116,228,36,238,72,115,13,11,70,164,87,140,185,196,142,172,3,
33,163,93,168,157,210,250,32,207,25,87,167,18,209,233,28,179,144,66,131,236,24,7,34,
214,108,17,242,63,246,153,189,229,165,143,139,206,104,205,249,146,84,231,209,115,223,75,45,
54,45,212,111,212,126,106,170,93,1,73,61,20,107,236,159,48,109,167,239,174,49,114,154,
167,179,48,241,203,48,177,202,52,115,38,90,98,97,35,245,141,137,133,135,160,105,72,113,
9,48,126,100,109,106,168,207,159,118,90,216,14,93,172,154,80,247,198,22,155,23,92,231,
172,113,38,157,199,218,109,204,227,76,10,85,205,122,137,145,198,152,3,109,227,141,9,35,
201,167,70,60,22,89,39,12,51,38,2,205,37,208,76,68,173,78,78,111,116,94,123,182,
177,42,4,20,132,32,191,26,152,230,52,58,72,92,227,42,57,21,91,140,188,123,23,143,
164,2,107,105,62,3,87,241,230,176,19,232,200,129,160,35,214,29,11,91,149,114,127,49,
249,69,248,84,163,229,88,194,150,56,13,2,245,155,119,148,235,77,158,53,89,145,56,158,
165,69,62,118,152,4,217,41,31,143,112,189,193,170,197,62,252,70,76,140,13,246,163,91,
241,165,161,95,238,96,21,107,60,176,30,164,37,120,252,253,237,71,219,214,109,210,246,23,
244,133,189,84,79,240,92,136,80,216,38,4,140,141,9,39,241,26,134,75,59,12,4,241,
84,202,53,160,144,174,113,0,162,167,203,191,100,155,48,67,160,5,161,246,187,168,189,184,
42,46,74,238,107,123,245,183,209,156,37,91,54,114,199,249,60,197,59,88,177,50,214,47,
182,130,191,207,235,116,140,140,180,101,180,76,108,243,152,153,208,210,81,52,64,64,82,245,
156,91,173,219,205,230,159,20,241,169,137,158,140,116,41,135,203,159,34,235,46,242,148,239,
104,68,242,31,91,77,189,4,70,254,64,99,18,45,74,28,45,99,175,191,195,130,160,207,
202,196,255,155,243,157,115,22,26,131,49,241,165,145,131,224,54,4,253,124,242,120,125,237,
7,49,89,185,252,1,24,116,48,100,216,61,10,4,77,222,95,8,194,105,215,133,216,124,
232,3,83,29,255,88,79,70,92,95,233,41,14,49,195,144,224,28,209,166,208,51,253,44,
215,88,87,206,54,34,0,147,254,152,24,210,44,237,224,190,223,37,129,124,192,64,50,28,
203,50,132,8,77,120,60,118,32,82,142,56,246,91,99,254,183,40,222,55,32,211,199,233,
221,129,230,132,113,216,46,29,126,61,182,174,25,242,94,242,138,44,20,225,22,5,10,46,
20,206,167,133,246,161,234,233,184,48,231,147,201,139,101,160,142,222,139,204,211,8,116,51,
237,143,11,185,9,248,43,43,255,120,28,232,34,111,33,249,241,49,107,62,217,23,146,4,
103,27,113,99,255,81,106,202,196,11,94,185,99,56,80,100,80,40,140,150,193,203,205,192,
151,248,190,49,247,80,130,147,133,77,72,44,104,207,5,23,169,137,165,27,146,113,204,150,
199,69,153,100,240,232,103,14,216,180,27,79,222,157,109,94,148,249,251,205,31,73,159,3,
217,7,103,45,60,147,54,17,122,173,100,27,54,118,8,95,5,253,238,80,42,182,104,234,
67,223,214,135,163,181,134,41,31,9,170,129,99,90,166,126,93,98,99,215,37,255,237,24,
80,28,192,69,26,49,108,132,59,70,206,161,246,162,191,112,121,190,192,255,151,216,98,249,
50,109,121,45,253,139,46,183,63,238,248,252,189,93,18,107,239,253,95,176,251,180,47,78,
205,189,54,152,122,21,63,183,86,117,204,187,234,34,239,150,26,200,231,225,201,161,186,210,
120,110,209,101,228,200,22,251,124,101,28,26,28,251,43,92,230,21,26,159,80,203,201,64,
237,234,126,234,234,102,121,134,51,166,92,180,229,2,196,34,141,92,130,87,103,171,54,104,
137,235,232,134,166,12,14,76,44,76,114,183,182,131,213,120,205,207,182,139,137,221,199,19,
154,74,188,48,118,18,115,255,49,157,196,21,231,93,79,235,122,53,135,31,109,211,31,73,
219,254,120,0,240,29,15,126,117,132,165,35,136,101,34,252,92,43,164,46,62,232,61,3,
15,128,214,32,140,228,57,20,238,112,68,238,29,142,81,240,250,52,205,23,211,126,89,228,
207,203,45,241,192,105,112,80,243,106,88,137,125,195,194,192,95,64,160,19,69,14,122,83,
238,138,50,70,164,59,211,199,140,187,188,55,129,106,11,74,2,116,125,16,238,20,104,27,
30,122,236,44,246,18,190,3,155,165,76,147,9,139,235,113,61,193,140,1,214,21,151,51,
26,155,145,194,150,215,81,74,147,217,19,234,219,72,95,205,140,221,152,31,172,176,13,23,
239,21,149,246,128,84,129,127,161,29,59,81,170,152,83,195,26,237,66,185,193,183,200,190,
67,208,169,48,11,85,112,60,12,254,126,184,130,25,201,25,70,16,0,164,182,235,143,192,
193,128,188,128,59,90,126,193,103,102,223,130,192,47,195,68,11,71,186,143,154,62,146,164,
22,82,215,141,71,200,179,57,234,149,30,206,32,109,211,107,255,28,240,110,248,139,235,154,
21,237,195,195,193,164,228,213,24,91,175,124,108,153,245,216,160,237,107,92,64,247,12,232,
133,221,198,112,45,214,165,212,50,64,198,212,239,100,95,49,15,61,99,95,154,12,195,217,
109,67,87,69,48,89,93,82,223,208,37,86,172,210,80,123,75,74,91,28,130,58,112,248,
159,69,106,24,12,51,135,220,169,84,241,57,38,206,152,4,196,86,206,237,134,17,201,246,
160,234,59,228,197,64,47,16,78,94,126,137,237,5,126,95,144,137,217,80,40,202,63,13,
231,77,50,198,157,236,196,225,200,60,36,61,29,191,154,40,175,133,227,9,208,98,251,119,
126,128,183,63,95,218,60,132,55,129,33,24,63,119,223,147,109,136,175,225,10,239,210,65,
117,115,125,26,89,128,174,184,108,8,186,140,141,161,191,215,150,55,52,104,155,84,252,42,
147,190,225,121,241,22,162,243,27,100,107,53,39,134,77,195,152,82,99,109,67,121,133,95,
117,106,47,134,70,28,187,98,153,248,34,58,5,223,34,255,50,19,171,48,158,83,6,117,
54,169,157,168,76,28,141,14,199,69,126,47,193,193,24,148,101,156,137,137,210,104,144,129,
148,92,131,249,76,125,205,253,200,208,173,9,155,184,34,25,93,55,13,191,217,174,138,98,
206,46,156,152,132,198,82,116,239,145,152,35,35,252,211,188,236,16,11,205,18,1,47,155,
125,140,186,36,81,250,86,113,83,67,177,181,10,28,60,65,247,71,208,5,131,223,74,78,
182,1,215,71,27,215,28,41,59,247,6,59,49,228,206,132,251,168,242,80,38,222,177,245,
97,201,104,4,57,25,93,228,3,236,216,164,249,214,27,122,103,53,103,91,81,92,177,8,
103,173,68,155,175,55,99,197,5,212,93,1,154,14,75,225,156,71,31,169,120,233,45,18,
251,203,76,74,47,38,96,220,230,22,10,54,215,87,74,78,68,165,217,53,29,216,135,168,
253,137,116,145,95,66,80,18,53,192,251,182,182,14,52,183,98,108,67,242,101,173,109,228,
134,70,140,36,222,208,235,192,77,222,182,111,53,156,142,155,99,42,167,14,78,66,83,161,
54,67,149,122,25,135,160,73,255,117,157,141,0,8,249,244,96,83,192,253,239,70,38,230,
195,80,58,171,93,54,128,121,132,63,0,117,16,93,228,79,75,202,196,216,11,61,159,251,
242,70,218,159,100,55,191,109,4,154,49,129,46,171,15,235,210,46,161,27,172,73,131,66,
63,203,203,153,184,224,237,98,198,45,55,49,111,130,251,90,58,98,225,241,244,130,56,92,
144,120,157,119,72,42,225,29,130,168,66,194,156,122,78,5,171,2,149,98,234,37,141,103,
52,195,2,48,94,110,134,179,247,240,181,191,72,74,153,195,20,117,220,179,210,11,123,172,
94,206,231,179,151,188,247,211,233,132,205,23,158,206,22,183,61,195,255,51,109,15,108,163,
95,14,214,159,209,123,210,79,12,171,95,142,246,55,197,29,164,205,243,127,97,98,232,115,
150,49,122,57,19,7,248,170,134,211,137,245,207,135,23,255,251,1,79,44,89,243,207,180,
79,81,178,230,41,107,206,73,182,125,239,79,39,212,35,156,55,8,197,232,237,250,216,133,
49,223,51,18,103,63,73,59,72,38,112,50,117,96,67,159,119,96,158,159,86,203,54,108,
116,118,72,115,182,235,89,100,86,213,228,133,100,40,158,141,27,222,132,196,38,86,6,75,
38,27,165,185,2,136,133,226,100,225,117,247,242,50,127,13,157,69,126,79,251,124,251,246,
162,111,200,244,253,188,143,83,244,39,241,108,105,27,89,68,179,141,134,116,191,156,122,49,
188,66,145,141,88,179,136,199,114,35,1,185,2,208,241,116,174,226,34,29,21,82,152,232,
91,212,79,192,71,206,254,30,251,65,211,230,57,107,190,33,48,249,123,210,202,219,111,239,
225,18,19,219,124,176,137,245,163,91,174,221,128,58,157,83,10,236,196,241,116,178,138,87,
233,233,250,53,255,139,237,211,34,169,244,150,147,52,62,15,20,45,198,222,79,44,69,51,
27,64,222,33,108,35,127,66,50,51,176,249,178,184,171,171,157,86,118,112,62,176,208,146,
48,206,66,250,70,64,49,228,214,92,136,25,90,6,218,241,83,50,105,74,200,194,166,249,
83,250,19,43,92,200,167,243,233,252,61,4,206,132,182,226,37,176,227,36,132,128,47,226,
252,214,114,3,169,27,254,190,184,78,46,119,170,122,94,2,22,158,208,206,162,197,147,126,
41,184,248,247,190,160,64,181,215,255,44,217,155,105,103,230,181,203,181,190,42,91,86,206,
212,200,52,243,141,242,137,53,181,19,129,131,86,23,249,187,114,4,32,158,80,123,84,159,
244,220,222,212,165,225,130,61,248,6,237,110,146,171,199,188,189,207,230,162,223,28,253,226,
233,88,210,192,195,68,224,194,71,20,226,245,223,127,122,202,29,227,71,4,182,33,220,112,
225,212,55,33,106,218,196,146,61,82,7,141,202,90,96,245,9,42,75,133,133,122,0,115,
112,233,130,249,2,12,0,155,14,174,211,148,17,22,58,150,70,19,187,139,113,242,75,118,
217,37,248,209,187,95,255,188,220,230,59,147,175,28,198,169,36,241,196,96,39,198,121,168,
22,38,126,58,40,130,31,93,59,176,15,80,189,123,175,24,199,215,93,43,189,85,191,197,
66,31,74,37,78,236,194,152,232,93,94,201,49,188,224,27,207,22,96,106,67,209,235,233,
108,243,52,235,40,40,196,230,251,63,109,20,158,50,59,174,137,180,227,10,61,200,184,222,
20,235,105,47,117,17,37,70,50,165,132,128,239,54,140,252,61,160,109,194,215,120,219,143,
175,127,83,162,29,70,204,252,116,12,124,15,19,163,239,156,142,221,75,231,99,110,59,219,
231,188,216,137,19,57,95,106,196,11,227,166,246,249,214,139,87,143,131,75,220,198,184,226,
169,22,159,186,119,55,228,9,206,50,209,57,127,161,52,87,86,23,91,235,185,234,192,107,
211,237,156,231,108,199,225,44,174,188,104,43,70,63,217,77,251,140,51,30,198,186,255,23,
4,140,171,211,25,80,248,27,108,194,30,32,139,76,99,214,73,2,91,213,247,9,213,220,
69,172,165,157,228,194,184,174,227,108,33,30,48,134,182,44,165,80,118,227,121,20,212,252,
101,228,253,39,70,50,4,165,253,201,62,223,181,58,217,113,142,159,176,36,99,159,210,9,
109,147,185,5,18,38,158,73,255,44,127,44,83,148,9,41,135,12,158,34,67,50,166,216,
87,230,214,191,175,253,183,253,173,243,17,30,143,106,163,80,191,157,104,127,213,141,13,195,
164,211,188,194,172,239,88,107,144,105,187,78,122,151,253,116,96,223,100,92,76,58,234,47,
188,243,130,79,60,141,111,103,19,247,77,24,216,127,32,3,79,45,125,143,0,189,158,230,
105,193,36,30,29,53,221,54,93,156,161,133,129,77,76,115,46,172,239,218,54,244,239,64,
97,101,100,156,164,248,158,70,57,2,250,242,215,227,105,159,143,35,223,73,46,204,167,18,
107,33,133,243,174,49,227,65,115,111,132,89,136,83,173,208,207,251,124,62,131,158,134,231,
241,12,128,20,42,188,207,46,154,177,123,62,47,115,190,152,160,247,12,249,18,30,13,72,
108,43,142,188,240,44,207,199,46,231,195,126,105,133,137,153,108,154,140,175,161,11,103,46,
221,39,105,137,49,133,11,165,11,69,254,179,73,79,228,30,221,206,218,132,39,181,5,187,
95,242,113,251,134,236,190,158,146,115,21,205,24,71,26,26,60,213,7,154,127,109,164,207,
194,179,12,141,35,156,238,29,47,133,29,1,238,254,123,127,194,235,63,207,191,196,10,30,
199,190,183,77,172,196,27,215,141,61,158,29,218,198,117,120,35,149,117,131,14,202,195,246,
0,221,71,216,70,71,6,87,183,50,143,14,134,44,46,216,137,152,148,221,176,38,126,243,
156,87,210,232,252,124,210,108,145,131,112,170,156,209,190,199,49,1,95,173,175,238,98,227,
155,202,9,42,182,156,160,144,65,15,243,25,159,54,56,239,20,214,249,171,251,85,209,159,
87,213,137,152,137,54,37,113,20,194,94,214,159,198,52,91,235,79,215,50,57,129,250,201,
176,54,206,75,48,129,162,147,162,173,186,82,224,106,28,76,87,165,150,97,21,10,24,70,
27,49,177,7,187,119,119,26,247,164,167,190,234,27,53,70,201,89,199,154,177,29,252,31,
170,22,92,160,177,107,199,174,25,186,166,27,177,107,2,153,247,19,176,55,126,96,135,234,
247,176,255,198,49,97,22,4,14,76,3,127,53,97,212,192,13,100,22,52,16,95,26,52,
192,194,185,244,91,75,24,6,91,182,10,47,205,45,22,231,152,240,210,129,20,34,218,85,
149,132,182,93,82,59,79,114,27,173,43,227,109,170,151,159,31,199,146,102,100,183,106,29,
38,101,229,18,40,218,142,61,62,87,123,91,62,66,79,188,10,240,88,149,117,255,137,152,
115,98,63,8,251,33,32,84,67,133,140,247,251,19,245,65,158,206,152,96,213,247,223,159,
138,35,112,176,23,109,176,94,14,68,253,73,75,96,226,106,211,207,69,44,51,59,254,114,
223,168,248,234,204,83,58,13,78,214,171,174,138,96,143,234,220,38,173,141,21,98,222,135,
137,20,182,152,9,98,25,136,63,79,119,122,239,121,212,55,231,19,156,151,48,114,69,77,
64,30,179,138,93,177,154,99,70,247,122,184,86,135,17,48,248,10,253,21,231,241,245,252,
187,210,75,254,38,11,199,212,12,235,34,195,134,139,12,35,108,213,194,31,252,65,154,200,
25,143,214,150,237,142,171,170,180,154,19,206,220,224,205,148,14,202,170,16,59,201,6,121,
218,245,147,56,119,28,47,96,243,95,157,190,37,203,155,53,195,169,188,55,249,20,206,230,
145,93,240,157,115,83,48,239,101,9,43,236,235,105,152,187,9,101,198,42,48,60,26,172,
88,140,197,139,209,36,128,156,243,56,184,182,40,241,124,174,160,174,176,90,15,122,213,193,
76,25,189,182,37,47,234,140,133,223,237,233,132,149,217,109,251,120,155,35,141,87,81,79,
215,238,169,223,247,123,172,189,191,173,247,160,245,118,187,221,195,113,162,30,191,35,20,209,
188,193,184,24,144,175,199,41,222,1,125,172,56,217,59,20,2,172,54,178,140,194,247,179,
243,121,3,254,232,102,243,159,162,114,189,209,150,203,211,22,112,192,21,30,164,5,195,128,
130,116,195,249,67,237,174,236,248,112,8,112,132,209,23,110,195,100,1,52,94,149,166,76,
27,88,201,235,5,12,158,135,241,183,125,150,208,13,155,165,197,125,144,149,22,236,50,33,
23,249,142,248,114,48,196,208,42,107,46,141,124,12,181,214,16,100,49,39,222,207,20,25,
122,79,214,130,155,153,217,38,69,223,205,131,221,147,32,181,240,86,230,117,224,207,239,147,
146,113,161,225,146,73,119,66,231,22,212,182,36,239,68,6,190,195,253,240,50,19,27,203,
194,25,46,82,124,153,108,67,173,207,41,223,173,147,151,112,10,180,154,167,239,136,243,186,
249,217,17,100,105,177,228,203,35,113,139,249,177,104,60,206,33,212,35,197,124,171,48,133,
92,33,204,197,215,104,222,163,178,196,164,7,64,161,215,207,178,21,41,138,245,22,223,15,
200,62,213,0,68,15,90,194,195,247,243,165,219,205,121,108,64,91,210,183,165,57,33,26,
65,113,227,38,135,235,13,210,160,53,10,212,219,224,177,65,134,205,166,27,225,105,220,220,
255,54,235,171,167,251,222,25,251,66,192,31,107,217,0,229,115,180,29,170,170,27,73,155,
97,196,88,207,40,12,28,255,204,15,48,201,233,211,254,215,115,100,26,45,199,120,88,175,
76,115,188,220,132,2,64,188,194,102,178,87,97,244,15,98,70,237,180,192,130,121,246,120,
75,177,104,83,249,105,231,215,197,247,250,11,35,158,12,11,77,218,62,126,20,252,59,148,
80,90,230,55,75,49,106,226,40,37,12,234,65,174,145,108,128,252,66,35,23,223,141,40,
26,196,109,39,182,117,49,227,18,223,101,61,250,97,24,199,139,1,203,235,253,206,173,70,
112,180,175,165,157,157,82,0,115,69,189,107,104,38,51,82,159,21,5,136,67,23,248,5,
226,144,191,54,246,54,166,172,189,89,156,160,140,181,9,76,50,71,172,50,205,59,97,230,
234,111,164,115,12,235,199,211,106,89,106,123,83,1,106,169,150,79,241,7,176,69,249,125,
124,32,181,107,181,19,85,89,9,191,112,98,215,210,118,77,251,249,152,10,68,58,119,81,
13,251,4,123,246,133,134,56,136,66,207,176,193,240,94,155,110,228,227,140,184,119,220,219,
253,120,190,7,14,221,63,191,158,239,239,199,143,143,135,156,32,231,15,78,210,94,238,221,
141,181,133,112,158,149,134,121,8,107,65,155,15,134,242,169,183,203,156,83,77,139,33,35,
199,44,147,205,21,140,54,55,99,224,92,240,26,175,246,104,25,134,101,169,160,150,77,250,
190,50,235,12,243,115,7,242,243,102,162,97,90,132,26,205,140,168,83,145,0,143,248,245,
186,97,162,141,175,82,178,178,83,52,225,175,100,49,149,51,235,115,228,39,218,158,190,106,
110,118,149,202,22,42,150,217,113,67,234,68,62,190,181,150,57,65,242,218,247,111,74,113,
165,94,129,155,189,125,121,243,35,123,151,26,236,215,230,250,173,181,131,192,135,62,130,216,
105,64,125,178,92,80,131,132,102,31,225,177,195,210,79,155,22,76,72,107,77,151,56,101,
101,47,159,4,231,228,112,196,74,156,199,146,230,212,116,94,199,75,233,119,167,236,196,115,
69,219,100,221,1,155,57,167,87,99,9,211,54,30,198,196,26,208,94,46,108,220,15,63,
25,177,176,7,59,241,212,110,240,39,220,64,26,220,6,58,81,129,83,3,78,170,137,216,
67,59,174,109,169,159,12,182,106,198,147,132,40,78,183,13,235,106,213,38,132,191,98,211,
222,223,111,238,159,81,187,230,254,190,131,118,211,109,134,251,141,190,72,142,60,144,9,109,
70,2,230,37,131,106,194,28,180,2,155,134,109,66,238,35,142,254,138,214,75,100,219,41,
58,79,120,33,131,157,136,90,181,157,51,223,31,166,210,102,223,103,27,218,39,236,167,156,
48,141,120,32,203,56,45,170,150,237,137,243,83,87,147,147,47,13,128,77,204,179,119,165,
212,123,103,227,105,217,9,239,102,202,89,78,198,149,163,239,232,125,132,90,67,190,164,46,
86,50,39,131,228,90,50,200,216,41,196,152,67,96,90,151,48,109,28,95,191,91,46,78,
115,97,34,82,169,163,152,85,224,204,147,236,27,56,55,136,128,158,125,229,180,192,124,172,
190,231,114,51,208,78,237,145,206,239,102,60,108,181,241,226,244,234,115,243,140,196,185,47,
17,95,113,106,116,153,96,87,70,175,135,244,226,108,50,227,152,136,156,76,106,124,81,244,
156,215,253,58,147,220,44,83,196,151,54,119,207,218,172,58,167,91,230,99,76,230,45,102,
59,86,216,44,167,191,162,215,39,246,47,206,4,101,231,49,153,169,37,187,42,42,219,172,
138,56,171,148,236,195,89,192,211,252,117,38,1,71,98,48,58,175,64,137,167,135,157,215,
10,141,201,162,136,122,63,52,160,237,6,121,184,185,111,144,133,3,232,51,188,240,19,27,
200,65,216,226,25,182,120,110,208,161,6,230,96,162,178,106,236,145,204,242,157,237,162,196,
140,48,132,111,51,136,18,147,75,194,79,202,71,173,191,98,111,229,38,45,50,246,3,221,
60,18,242,106,73,221,52,214,239,102,2,107,134,145,254,70,56,150,51,181,49,178,25,23,
26,211,144,49,105,85,98,170,113,14,120,36,89,215,125,117,170,125,60,19,43,139,192,166,
153,25,73,149,207,83,90,251,232,63,115,185,248,44,232,231,140,175,235,21,140,26,86,213,
217,142,104,102,55,185,148,47,78,203,102,234,60,43,90,34,99,248,156,22,59,210,20,174,
74,43,22,89,243,208,50,207,12,188,240,113,44,134,216,143,166,175,63,159,0,62,44,248,
236,56,186,175,140,183,117,52,73,235,44,137,37,25,42,231,47,181,93,58,46,36,253,251,
149,159,57,79,39,109,103,219,54,49,59,207,165,78,43,201,166,55,51,55,99,209,195,207,
183,9,63,33,60,111,218,178,216,84,241,151,68,74,22,155,174,1,26,83,27,58,116,134,
210,193,86,18,13,107,188,153,44,160,137,200,147,210,222,218,143,25,198,9,198,154,56,222,
103,133,114,92,50,57,149,50,43,161,81,218,224,149,101,50,217,65,121,121,252,183,241,66,
141,53,56,37,160,159,43,170,166,193,190,248,183,36,31,219,199,62,0,175,87,29,219,109,
22,112,16,41,83,192,5,187,173,237,50,187,109,201,195,254,0,38,102,211,248,208,105,105,
250,122,168,175,61,68,62,67,133,38,121,155,206,81,238,194,124,232,124,46,23,114,85,73,
124,81,24,56,169,253,156,206,32,108,204,150,98,38,191,215,94,154,166,43,223,187,104,127,
149,225,212,140,199,247,233,40,140,186,54,231,116,198,179,56,98,173,78,125,237,58,142,106,
171,83,187,243,50,7,195,126,227,91,167,166,168,247,41,93,141,13,154,163,243,74,101,154,
36,15,193,153,61,134,64,146,207,198,164,220,80,223,48,22,129,77,60,191,124,44,202,149,
118,194,224,216,181,201,143,49,6,99,98,252,222,34,78,24,24,109,55,236,115,228,95,157,
206,201,218,228,86,84,58,195,151,254,253,108,10,114,188,203,233,210,76,24,197,156,67,179,
21,127,164,151,34,22,69,187,244,85,185,124,230,172,124,190,64,194,90,176,50,200,90,59,
191,202,203,1,107,109,102,183,45,136,251,11,76,156,212,37,14,113,25,249,129,43,153,11,
87,235,208,209,59,60,22,224,128,136,107,232,99,206,170,243,105,63,240,170,148,105,41,11,
157,48,221,120,117,182,173,211,203,225,91,147,182,240,81,231,20,183,243,180,175,120,210,180,
100,74,223,200,83,118,28,245,58,213,227,168,109,165,237,90,24,169,213,250,25,135,224,155,
202,142,107,158,179,60,196,17,165,252,175,215,79,81,251,200,89,124,191,141,88,150,206,231,
230,164,181,47,133,121,181,197,165,29,59,108,109,207,183,249,200,209,2,87,231,172,180,232,
163,137,85,226,85,173,54,165,51,254,185,5,37,247,143,49,155,46,219,147,241,189,26,203,
136,83,75,81,12,32,173,219,157,250,183,169,241,22,19,207,234,200,169,252,123,227,28,94,
147,15,39,184,163,135,202,246,179,86,38,119,237,205,252,55,23,211,201,157,13,20,135,192,
65,82,197,81,106,241,180,125,100,92,15,221,217,24,111,195,41,94,104,145,125,211,113,161,
218,215,99,226,60,18,93,152,31,55,141,40,82,222,161,241,89,74,113,132,53,47,8,201,
85,198,121,204,117,42,92,157,70,61,153,78,14,154,107,251,218,122,119,119,167,44,92,175,
119,208,186,123,208,201,116,119,32,15,119,119,59,93,191,19,209,246,93,108,211,60,187,219,
53,236,97,187,93,27,91,20,246,185,94,235,172,234,116,60,16,27,224,196,213,122,45,216,
208,92,236,51,137,134,106,93,11,43,105,94,117,87,42,199,212,143,84,182,105,78,144,117,
153,117,31,202,43,229,171,198,99,211,216,106,218,118,73,172,181,40,92,50,79,114,240,89,
67,110,210,60,199,52,38,153,4,38,222,156,146,224,50,23,147,118,210,180,13,140,100,122,
59,14,154,190,186,116,226,43,103,74,71,40,83,109,222,130,250,4,234,217,87,213,197,242,
98,149,173,24,110,207,105,19,126,107,196,52,37,55,190,239,199,62,142,167,129,156,158,189,
86,100,232,71,84,100,96,47,180,59,47,54,220,231,29,91,131,25,87,208,133,8,255,27,
188,37,161,229,141,177,134,166,155,70,22,222,96,162,248,41,154,253,164,161,108,173,248,145,
143,209,215,62,25,204,81,140,212,44,101,230,244,178,220,33,166,144,113,192,58,226,27,9,
162,14,91,59,121,120,0,185,131,255,40,188,134,101,183,227,247,195,170,29,173,166,77,30,
20,125,188,18,247,183,222,5,161,183,1,7,241,1,90,91,94,191,94,195,75,107,205,75,
92,191,41,219,90,20,183,133,156,110,24,237,2,23,2,107,63,182,146,235,175,227,17,184,
175,50,26,3,148,39,107,198,105,242,28,17,147,118,43,69,67,70,228,32,14,103,130,142,
80,184,34,251,61,197,220,224,90,222,55,28,48,87,2,2,78,225,247,64,198,51,255,244,
111,81,246,233,167,159,105,19,216,233,239,161,188,76,22,253,62,132,156,69,204,219,76,215,
95,110,243,119,170,40,230,239,153,219,37,223,95,194,246,229,252,254,146,247,199,207,19,255,
62,109,227,13,11,178,235,247,91,248,69,37,71,181,217,131,64,115,143,212,219,179,108,97,
131,45,50,108,15,63,212,214,227,246,219,186,221,67,158,14,124,153,251,218,175,61,28,179,
105,246,208,95,95,237,245,247,229,209,76,251,254,110,79,251,223,227,182,240,10,108,213,211,
78,145,131,152,14,7,155,140,168,163,176,112,204,71,182,45,242,139,28,67,225,204,28,88,
64,142,141,255,37,79,103,28,218,74,180,1,38,238,33,173,98,220,64,62,214,14,128,8,
167,203,96,99,18,227,69,38,26,95,185,210,91,106,156,37,195,32,112,90,183,147,94,164,
124,54,56,243,186,61,198,123,119,153,100,140,35,16,222,69,42,222,237,166,194,107,1,128,
59,34,225,131,168,62,68,225,70,216,98,39,104,53,251,92,175,239,182,9,13,19,38,206,
35,146,174,118,47,92,196,203,107,196,75,1,21,175,136,95,24,155,53,202,111,79,236,195,
66,200,240,127,13,87,30,196,33,152,16,250,137,182,134,227,201,231,50,237,237,197,207,63,
249,115,228,125,188,241,118,78,210,125,110,215,250,138,112,107,171,251,216,94,151,181,217,161,
254,53,91,115,108,251,113,226,203,147,245,233,241,224,247,180,202,15,65,30,104,19,218,140,
55,205,62,78,252,12,230,160,83,161,91,41,111,2,180,53,63,195,26,121,185,21,94,226,
150,120,153,210,249,176,239,7,228,168,169,73,240,218,231,249,193,227,164,253,149,198,47,127,
248,120,104,253,62,198,32,74,62,90,8,175,140,140,200,201,247,103,77,115,221,62,219,61,
218,135,123,210,97,120,0,36,2,31,246,3,62,40,51,6,177,27,247,3,234,48,94,176,
19,37,93,33,76,156,86,249,152,234,85,85,77,218,49,157,207,239,7,28,220,3,10,81,
31,80,119,151,69,89,39,103,51,129,236,33,24,132,98,35,10,11,3,215,30,50,202,133,
117,102,87,187,59,109,60,60,32,7,137,133,240,128,59,159,65,68,188,104,118,113,125,100,
204,118,47,74,182,34,250,74,125,188,14,174,230,196,103,171,70,249,161,144,166,123,248,143,
54,200,118,95,173,215,205,214,194,57,18,100,253,22,116,102,182,176,159,61,197,91,242,158,
148,53,107,243,190,245,197,35,175,231,144,59,243,218,244,62,147,109,20,241,183,158,48,48,
251,89,238,236,7,185,155,249,76,132,197,29,193,111,183,78,144,121,249,239,125,67,118,147,
239,211,48,221,242,81,246,213,200,118,220,0,54,34,71,201,142,5,72,226,128,65,184,28,
64,192,54,221,239,118,120,197,195,197,1,126,247,126,216,53,108,167,124,34,59,51,218,103,
3,70,14,246,123,182,211,152,27,253,237,31,80,222,69,76,194,204,215,61,24,214,251,110,
127,119,135,127,63,86,20,196,47,102,63,200,106,126,214,226,66,242,9,112,3,60,190,174,
161,47,113,175,235,112,119,4,56,126,235,40,187,18,166,18,3,65,247,15,123,160,223,94,
220,74,177,161,210,155,232,195,48,220,61,68,59,235,38,59,113,50,29,46,247,160,133,121,
159,39,85,185,145,133,67,208,59,99,27,222,221,25,112,197,15,165,38,222,221,131,126,96,
225,226,195,221,238,170,216,125,4,77,44,71,218,227,206,174,222,81,92,81,220,233,173,194,
84,190,19,122,255,118,139,15,250,45,217,171,154,9,9,118,194,22,181,222,163,234,57,211,
95,60,103,104,139,254,149,238,87,56,190,122,187,38,14,174,215,171,237,122,181,178,32,88,
77,41,189,190,120,125,94,160,146,181,202,214,55,0,96,155,65,108,106,199,37,71,184,193,
16,253,53,17,14,238,244,88,119,147,191,95,77,188,228,239,223,26,179,246,118,201,182,95,
191,123,7,83,65,91,81,21,225,12,75,59,80,124,230,83,123,143,120,0,38,236,241,158,
58,144,101,99,111,152,57,88,114,92,221,118,15,14,134,213,160,22,19,114,3,16,151,48,
88,162,105,210,132,109,225,4,69,216,112,148,0,206,114,40,0,208,15,116,255,127,85,223,
232,22,111,149,142,75,58,116,244,167,163,200,87,176,231,186,66,204,196,61,125,25,15,128,
46,90,185,79,153,69,166,205,3,126,129,187,232,87,90,159,16,183,198,253,1,214,134,135,
61,127,195,3,50,80,246,117,23,108,40,222,87,238,135,218,152,156,190,118,83,31,203,27,
19,230,78,153,56,36,76,140,84,142,49,63,251,33,211,191,17,218,112,47,213,191,73,190,
11,53,249,34,51,205,62,237,123,249,59,163,251,129,152,138,187,221,195,196,176,220,101,223,
139,188,87,206,105,109,237,136,152,0,71,195,1,185,136,246,198,247,186,11,231,11,197,151,
232,156,27,197,110,239,73,1,130,61,91,13,235,61,93,118,115,28,252,56,129,253,109,87,
201,103,126,235,154,207,252,215,245,27,118,223,7,129,241,210,241,164,159,237,210,155,46,197,
54,110,242,229,237,61,96,123,219,119,57,103,247,190,125,8,203,200,212,129,95,163,233,136,
224,4,219,246,1,99,233,196,7,193,16,110,27,237,32,38,147,216,68,176,18,172,79,216,
1,82,9,251,174,247,208,63,128,54,105,140,189,113,12,6,107,216,112,44,102,63,39,131,
250,138,162,163,222,171,225,169,193,115,117,159,253,45,53,64,7,76,128,17,142,62,64,76,
182,127,211,174,133,79,31,153,8,123,189,227,107,25,237,53,116,93,131,205,19,175,205,7,
180,73,118,119,116,31,25,36,230,181,195,77,241,205,187,216,65,112,135,219,40,12,244,187,
81,174,160,253,180,191,187,108,56,41,15,131,27,41,177,52,124,160,103,249,125,111,103,98,
99,70,176,92,168,119,172,19,96,100,76,84,31,88,237,64,227,26,239,38,144,54,221,37,
234,91,43,50,45,7,163,222,77,223,103,93,231,217,248,228,221,157,241,179,209,94,4,103,
41,30,147,76,108,107,88,194,121,12,15,228,119,147,239,189,99,95,45,30,100,175,63,59,
9,157,194,3,222,173,30,48,110,49,176,23,181,223,226,2,174,154,101,203,246,3,97,99,
224,178,90,205,219,161,111,199,80,223,11,184,245,53,166,222,196,66,253,208,246,27,89,205,
32,232,166,3,228,118,238,116,255,129,191,55,236,46,57,110,26,33,189,205,18,79,27,59,
178,131,245,123,224,51,212,28,79,253,110,217,96,175,55,97,149,125,88,127,39,102,169,8,
159,131,210,232,69,135,126,48,193,57,189,91,139,95,75,0,131,248,13,249,46,13,251,47,
211,120,177,250,69,251,196,47,146,160,223,79,160,224,207,215,159,65,158,127,254,28,135,159,
207,207,195,243,243,243,3,252,143,129,187,24,240,79,101,79,62,180,10,160,19,120,136,230,
180,92,111,200,73,52,46,81,119,251,65,99,132,131,248,198,251,61,217,80,204,195,59,65,
232,90,16,71,11,233,215,107,133,183,203,232,240,255,1,209,33,188,93,221,143,28,197,17,
159,25,109,207,160,30,77,46,59,187,115,123,235,219,11,40,50,8,251,175,112,66,94,18,
69,9,1,129,20,11,41,92,4,136,59,204,157,140,72,30,32,156,45,30,136,132,63,32,
81,100,133,187,179,32,196,119,225,6,20,229,205,34,74,222,9,226,17,137,151,252,49,249,
85,117,87,119,245,236,58,79,81,198,174,253,186,253,232,174,234,143,234,238,170,223,47,251,
31,95,15,201,131,143,226,107,66,236,119,14,55,208,211,116,162,47,132,162,164,79,237,36,
124,240,172,8,15,15,220,223,28,111,54,34,88,16,216,130,60,98,196,157,148,57,7,144,
80,104,100,203,0,80,64,190,131,140,233,203,90,200,184,233,38,196,99,33,95,116,169,191,
24,191,31,223,105,38,20,64,67,167,185,37,103,50,187,0,198,146,144,39,17,69,148,229,
133,207,37,116,240,126,140,23,196,63,80,151,158,192,48,160,143,227,175,109,135,31,196,175,
226,7,59,226,185,214,53,235,186,245,78,126,248,122,223,135,104,203,247,80,134,130,2,169,
173,132,212,81,29,219,202,133,155,112,184,100,69,113,142,33,117,143,195,144,81,60,4,177,
88,138,92,225,26,19,149,56,10,81,89,197,184,72,96,7,14,11,107,209,136,80,255,152,
117,235,160,152,237,208,180,230,212,180,81,230,201,58,174,14,50,199,77,176,96,223,7,253,
147,246,33,149,19,14,251,166,16,24,148,0,130,255,172,34,7,230,89,19,245,165,199,93,
106,60,141,217,148,180,88,227,172,120,140,27,228,84,23,84,78,122,47,30,192,128,85,5,
117,90,212,194,2,196,154,148,60,162,163,223,122,132,116,24,143,69,65,229,4,88,3,210,
161,41,37,26,72,201,40,40,110,32,15,207,232,132,107,125,221,213,65,234,177,178,14,150,
140,93,85,78,56,156,135,106,97,77,110,44,146,7,152,189,211,209,21,147,30,113,211,78,
167,20,86,8,65,22,248,98,68,72,205,192,146,111,185,64,128,178,192,103,42,192,63,162,
18,198,230,124,240,221,212,108,3,206,111,45,203,145,135,163,172,203,60,35,141,80,53,178,
81,222,2,32,13,109,101,52,30,46,117,103,40,247,2,133,103,251,76,187,80,135,123,103,
189,149,199,251,55,39,104,12,44,150,239,9,178,151,74,95,81,187,48,16,148,122,228,132,
240,191,91,134,248,104,240,201,70,240,224,80,84,22,10,100,162,244,10,218,30,67,225,5,
45,69,130,202,11,74,204,116,232,31,76,150,192,248,31,107,107,56,178,165,150,52,158,10,
25,9,28,204,14,109,170,97,110,99,124,148,44,208,162,22,181,93,95,71,216,104,104,242,
247,250,59,187,242,248,230,221,27,199,92,7,116,187,9,218,210,132,34,45,184,252,20,209,
139,214,148,23,28,166,198,1,249,62,116,159,2,159,200,38,214,54,28,151,15,3,148,11,
132,72,251,184,84,130,100,47,40,236,207,37,130,112,172,76,97,24,161,144,171,138,156,210,
26,201,246,13,132,178,239,215,214,132,131,148,176,176,215,28,72,172,21,166,41,70,231,68,
29,154,102,178,142,39,19,122,254,80,168,199,83,161,73,29,31,191,249,29,117,157,195,108,
48,161,254,75,54,225,14,141,238,129,18,81,144,50,234,150,83,144,158,10,66,139,49,125,
131,24,54,149,16,102,124,44,15,7,126,83,220,109,77,41,97,200,4,51,144,146,242,102,
81,118,212,134,132,47,65,189,165,58,172,5,156,239,113,128,195,69,141,80,173,46,84,107,
93,93,45,228,145,80,205,239,29,74,53,223,188,118,229,238,116,58,235,166,211,14,163,26,
11,250,15,226,163,89,152,120,132,218,95,102,66,126,111,140,172,244,255,77,174,210,19,57,
230,143,242,122,208,127,72,232,43,40,15,136,182,104,49,232,22,22,86,19,51,177,16,108,
12,10,76,181,67,125,107,192,36,212,222,74,145,7,135,204,5,155,193,112,44,121,168,199,
165,96,174,235,95,244,149,75,133,214,225,243,185,146,2,227,61,205,38,20,138,110,242,36,
241,132,90,162,192,188,121,138,115,142,163,116,105,155,78,10,255,171,4,131,56,42,169,191,
81,198,114,62,90,107,168,2,174,18,2,253,154,96,97,171,203,186,42,96,218,130,180,50,
87,221,59,188,220,151,254,241,55,199,119,239,190,229,204,217,4,94,180,244,34,212,67,76,
123,65,218,201,42,56,185,97,94,168,39,144,174,138,144,150,30,114,223,41,216,126,84,145,
84,121,134,8,84,135,35,201,163,51,101,111,103,126,156,206,67,160,173,207,29,16,193,27,
154,53,188,147,37,35,141,196,186,123,25,139,34,198,140,144,203,252,210,44,220,116,207,251,
202,255,177,183,103,50,26,94,187,117,11,239,152,104,193,101,180,20,42,97,168,8,16,55,
1,58,213,86,42,29,160,90,202,226,119,145,179,149,103,121,198,192,99,49,124,162,62,84,
207,124,84,229,161,254,16,26,222,97,115,95,61,150,108,196,222,194,152,40,17,189,153,169,
158,94,26,205,32,43,221,150,70,29,22,244,197,49,238,141,175,234,249,15,250,96,255,171,
219,223,255,244,211,39,135,150,140,16,219,62,245,182,161,18,195,41,144,118,133,41,199,54,
53,64,3,107,36,227,91,195,165,29,57,211,101,238,38,195,68,5,148,80,106,187,35,255,
91,220,133,57,233,35,227,116,16,24,62,47,179,130,26,119,70,211,74,148,64,205,130,31,
45,195,175,166,44,126,109,35,228,3,227,177,204,5,253,225,97,152,222,158,252,55,230,241,
117,150,232,16,22,112,57,10,50,37,137,142,18,246,81,202,10,114,108,57,235,119,144,166,
92,177,38,148,208,140,21,104,182,112,47,213,173,81,65,36,144,114,169,96,114,40,42,207,
92,139,47,9,25,1,111,33,0,220,145,215,66,13,105,106,60,132,23,19,132,27,12,123,
101,92,130,146,254,215,205,0,131,156,12,78,195,22,221,67,63,235,50,84,157,157,244,189,
248,230,247,143,191,217,155,234,222,13,71,110,130,14,13,213,20,148,7,153,229,33,253,71,
133,62,39,112,1,213,0,139,130,241,152,172,135,187,180,41,12,176,236,108,24,5,121,66,
149,206,201,27,38,151,152,163,235,67,199,231,22,146,123,104,217,76,70,133,172,108,108,198,
238,16,28,169,146,120,130,161,141,218,11,155,130,255,34,190,34,122,9,141,121,109,71,243,
46,137,215,195,165,119,176,69,99,131,30,252,58,34,92,19,139,73,39,203,66,112,191,34,
81,245,3,87,165,82,212,151,18,36,43,157,107,233,165,86,9,153,54,80,175,213,174,164,
1,228,36,224,227,41,128,19,82,153,75,190,42,4,46,134,134,133,194,36,27,72,30,106,
89,242,255,173,219,113,119,132,164,164,36,66,19,85,239,111,60,177,145,208,27,69,13,145,
120,159,228,147,93,104,233,130,215,210,63,111,78,3,19,156,155,11,164,35,161,31,229,232,
74,104,55,52,27,115,40,112,70,83,181,94,190,229,74,155,225,53,149,62,155,185,20,90,
163,161,62,42,43,89,255,54,102,228,71,165,58,51,84,65,213,9,157,45,63,37,5,184,
108,75,78,170,172,21,246,62,173,117,60,144,155,66,78,112,244,93,101,48,128,192,141,9,
240,152,80,127,149,122,247,174,84,225,47,77,169,192,173,73,147,116,227,193,95,199,178,134,
160,49,152,254,230,230,224,247,251,59,167,253,110,239,117,242,229,209,241,209,51,9,126,44,
177,194,50,234,48,241,77,185,97,78,22,249,99,142,39,152,142,213,42,23,222,68,158,243,
98,202,74,42,114,101,36,31,78,249,129,185,210,181,145,92,11,135,223,98,138,97,30,139,
25,48,95,46,241,10,139,254,135,73,200,2,216,96,151,32,192,28,162,163,112,55,88,130,
76,47,45,165,213,147,193,244,113,145,45,43,175,223,38,230,165,214,117,2,191,167,45,150,
64,138,71,187,134,129,177,116,119,173,118,144,58,191,180,104,252,160,233,154,255,39,100,152,
51,113,242,246,111,30,29,145,238,53,87,98,236,0,180,215,80,217,137,171,83,24,11,200,
2,149,243,217,141,115,233,76,202,61,138,151,172,164,200,121,236,158,194,191,195,189,221,103,
96,22,17,83,71,161,112,228,26,107,72,242,21,61,48,166,207,23,76,242,184,101,104,50,
226,101,234,20,241,97,14,182,235,94,102,240,7,227,209,56,9,191,38,30,228,5,83,201,
40,86,187,145,167,30,158,251,197,231,62,209,192,241,123,148,178,255,82,243,228,201,195,85,
201,11,101,26,142,216,76,4,151,22,59,16,47,161,218,245,199,216,50,31,156,60,5,51,
157,158,243,190,219,235,95,126,252,143,189,87,14,143,254,85,107,166,75,183,163,62,150,5,
11,121,79,19,213,110,89,55,109,28,197,221,67,167,41,81,144,115,99,233,53,43,160,20,
30,25,192,139,119,3,115,103,13,163,251,136,169,52,159,172,123,101,133,222,109,64,225,89,
166,225,38,149,26,167,118,209,183,29,178,200,186,244,242,144,252,206,124,2,20,183,87,170,
164,160,218,49,73,96,168,34,212,87,252,86,205,247,188,61,228,145,47,12,109,191,24,232,
125,92,186,30,195,86,33,87,179,109,157,87,93,187,117,172,88,130,173,196,43,188,75,239,
246,151,79,250,19,217,11,251,245,107,123,159,29,29,221,170,185,227,140,189,52,99,55,64,
57,66,33,163,96,177,82,190,93,193,183,242,201,102,146,185,138,78,80,89,177,129,131,198,
246,250,20,192,134,34,100,252,135,68,98,78,72,200,194,156,196,187,113,113,33,81,13,24,
125,171,65,102,169,235,82,33,149,214,84,75,41,245,101,138,145,233,83,105,138,20,118,128,
128,172,74,135,30,206,96,111,129,224,215,153,128,183,21,120,107,33,14,176,9,96,98,35,
109,200,178,155,105,27,105,177,222,19,183,234,41,155,169,21,233,54,54,232,6,246,155,225,
233,236,188,223,43,252,224,100,231,172,247,187,39,219,183,174,238,63,247,217,103,199,103,14,
165,137,120,62,152,0,172,145,173,57,25,229,170,101,8,178,8,186,35,101,165,54,20,168,
64,243,48,98,201,42,62,74,49,68,210,136,185,149,121,204,4,100,151,130,197,47,30,2,
152,88,190,244,209,100,253,157,23,3,15,246,65,224,28,33,85,48,143,112,58,198,35,163,
99,199,199,69,121,133,105,62,197,113,47,144,205,131,173,56,120,239,77,73,89,239,21,163,
136,136,155,227,232,135,240,26,6,107,202,29,149,65,128,218,45,185,216,86,161,25,185,61,
218,166,105,83,91,206,48,20,206,26,50,158,108,56,95,239,79,118,118,127,215,63,235,253,
134,163,247,246,255,12,207,225,230,113,207,243,16,118,36,105,27,143,64,48,3,18,146,163,
232,42,164,135,75,82,162,73,19,253,83,108,161,1,22,94,46,137,250,137,103,23,172,16,
222,91,248,157,142,34,60,101,56,41,246,45,252,179,33,98,189,79,243,87,184,69,185,158,
239,84,123,241,102,33,100,56,70,135,243,51,188,66,218,87,107,68,178,142,44,186,44,240,
35,219,142,246,99,105,35,94,150,159,226,167,211,248,135,142,71,91,117,11,66,142,37,161,
213,195,124,99,99,99,65,50,67,23,130,88,183,251,123,161,255,248,114,191,123,230,84,240,
139,219,183,95,221,137,224,91,131,163,93,63,7,145,163,208,117,214,116,112,149,113,151,38,
147,14,64,115,93,18,173,41,20,0,74,200,104,87,76,148,3,0,147,37,18,0,122,129,
60,241,172,40,180,35,158,135,116,189,33,156,141,31,39,21,248,130,159,224,124,162,106,130,
48,21,44,27,193,19,85,146,238,82,187,209,95,30,70,229,8,66,198,80,127,174,155,209,
18,209,123,231,138,26,166,73,183,229,26,50,38,92,5,76,61,78,58,172,217,54,112,179,
129,27,216,107,35,128,78,64,58,203,27,112,220,221,100,3,137,190,144,78,11,12,29,207,
64,195,173,55,112,187,225,196,109,243,159,94,124,177,71,47,59,113,223,245,183,131,195,163,
191,30,255,244,202,14,121,122,142,101,89,102,116,243,0,44,150,101,180,154,37,196,130,170,
84,251,15,220,105,29,34,5,245,221,22,245,34,6,28,20,185,66,1,172,175,80,208,126,
30,33,135,30,132,101,174,192,222,204,96,252,139,207,243,220,193,85,170,116,235,56,10,187,
198,164,59,109,108,106,198,247,70,99,2,179,61,33,181,54,53,249,4,34,51,204,63,27,
51,117,109,204,218,28,119,173,60,151,181,33,108,152,205,44,15,40,161,8,180,52,100,163,
224,125,214,139,119,208,237,203,216,206,248,189,31,3,15,142,222,120,163,115,215,196,75,103,
171,20,147,99,128,82,164,159,86,250,239,17,134,72,160,52,39,29,76,209,25,127,140,230,
127,167,115,168,33,69,209,181,238,53,177,10,109,217,182,180,71,159,175,194,203,75,118,229,
11,221,157,131,195,160,144,244,138,4,121,62,133,102,89,254,218,148,170,182,52,203,16,148,
198,148,203,44,1,38,70,230,41,72,45,114,243,102,100,63,60,224,165,236,108,54,49,80,
127,39,118,35,155,181,88,114,226,165,86,236,72,23,116,194,175,249,201,160,226,105,174,237,
216,224,238,195,155,155,36,215,221,104,250,163,254,240,217,190,120,217,125,246,141,175,110,223,
126,123,143,79,58,89,22,51,44,116,103,100,29,209,50,91,214,95,242,220,153,184,237,212,
223,187,229,11,63,30,30,183,68,75,153,227,174,66,153,58,50,53,13,12,212,23,186,182,
181,69,46,195,36,89,120,165,33,243,213,200,217,171,220,11,51,112,67,76,161,44,188,106,
56,175,116,51,112,205,48,228,226,8,154,79,25,176,244,210,132,110,179,50,232,200,89,81,
68,122,222,102,188,146,39,155,110,142,255,232,221,211,59,103,59,50,223,111,223,185,125,251,
195,15,247,15,88,143,238,194,163,214,66,125,252,184,117,11,70,234,160,96,13,180,172,67,
178,10,122,52,159,81,177,46,11,53,3,232,169,38,12,49,249,10,88,242,1,22,67,10,
7,104,134,188,27,229,106,222,161,192,240,177,82,75,67,88,87,165,86,175,139,254,240,153,
139,239,203,76,122,119,239,199,123,79,61,253,90,104,207,29,115,36,58,69,80,221,49,104,
139,78,200,124,220,248,112,5,232,33,47,106,22,13,30,80,250,66,158,104,34,87,170,210,
35,67,177,212,130,202,48,34,7,124,238,84,49,165,206,105,149,61,22,117,108,194,11,7,
87,217,233,133,23,187,71,255,32,85,191,118,109,239,236,202,79,102,143,190,254,196,19,215,
182,173,170,140,85,150,51,203,48,82,38,128,168,168,20,178,82,81,100,186,73,158,151,40,
115,39,243,77,127,110,248,195,157,221,211,111,75,1,246,246,182,159,63,120,122,219,199,0,
132,51,14,194,88,35,199,74,238,181,35,187,26,60,82,33,208,153,132,246,110,136,39,25,
112,144,212,14,101,161,170,161,240,111,67,206,28,49,38,109,146,140,89,54,55,125,233,127,
126,248,226,252,68,170,242,220,175,174,255,236,173,253,95,158,189,242,121,143,20,245,130,152,
202,103,150,88,33,35,3,73,241,95,32,119,135,192,150,161,34,43,222,238,151,46,188,182,
11,33,20,141,236,252,227,154,111,110,182,36,232,253,0,104,151,226,158,93,248,211,119,79,
165,184,216,15,254,122,142,66,206,81,200,249,156,164,173,100,108,171,2,102,201,202,190,169,
95,171,76,130,6,59,232,190,145,99,61,97,92,9,107,150,8,120,162,231,176,90,118,108,
165,110,181,240,180,134,19,191,118,14,33,182,192,4,89,223,87,237,241,209,189,151,206,100,
254,186,113,227,183,219,253,124,222,85,224,63,181,80,6,73,27,145,66,213,62,94,226,208,
249,150,38,106,8,180,242,161,5,198,102,31,60,92,161,117,23,131,52,82,104,178,200,214,
184,117,52,158,132,197,239,207,206,166,47,124,114,242,146,20,116,123,239,248,55,95,124,186,
125,244,131,132,183,49,217,56,74,60,78,173,71,61,39,25,179,42,94,127,200,76,17,216,
70,235,70,157,147,211,64,49,23,45,190,112,121,231,81,41,220,149,175,250,251,127,249,214,
237,251,68,101,48,247,23,61,8,173,28,178,213,62,24,57,63,193,114,84,24,187,106,50,
92,129,77,66,37,156,111,53,138,251,212,143,33,231,47,63,251,174,156,63,102,123,183,62,
183,159,255,253,172,25,135,245,4,95,91,40,219,214,12,130,178,109,209,147,168,50,193,28,
47,150,160,103,147,89,59,25,249,36,61,172,14,155,7,77,66,87,221,248,51,168,143,14,
223,121,41,172,170,247,31,235,175,29,36,231,121,33,159,214,255,195,171,67,126,6,90,193,
250,66,115,193,163,133,35,39,136,176,108,115,228,89,53,196,211,172,18,24,220,196,87,113,
31,117,152,191,28,255,226,27,111,60,213,107,138,16,128,118,49,84,228,192,5,181,9,145,
60,21,58,16,59,142,137,239,135,142,26,232,72,120,140,51,206,113,29,66,28,50,22,34,
33,87,219,40,116,49,56,18,220,243,172,158,163,193,181,91,158,124,161,160,25,151,148,16,
128,233,136,80,9,62,156,41,226,192,83,20,171,70,207,97,35,42,235,101,128,135,184,213,
35,161,126,167,167,33,228,40,187,114,255,173,3,208,122,100,196,3,7,130,160,209,22,64,
40,228,111,28,26,53,226,115,112,234,32,181,48,32,105,166,75,82,10,5,246,16,1,251,
22,194,190,230,168,177,76,213,164,232,28,196,166,190,129,183,117,59,247,132,37,53,52,208,
54,129,29,206,119,68,33,15,145,99,239,211,211,24,55,249,252,115,55,110,108,45,198,35,
34,241,116,100,114,139,33,43,83,242,24,84,70,108,176,177,34,101,106,177,50,35,151,128,
14,230,233,61,121,13,146,79,34,251,92,184,247,121,178,212,64,158,41,229,216,125,57,218,
240,198,206,253,237,193,215,110,121,14,39,236,188,140,198,40,22,96,141,192,132,178,224,159,
95,40,158,188,177,16,225,73,17,241,177,5,125,76,126,231,220,227,177,190,175,238,92,93,
65,26,181,88,226,241,67,216,221,162,246,28,82,163,233,195,196,141,194,60,82,144,186,78,
57,158,100,18,180,49,210,51,211,28,48,70,241,205,18,123,139,230,56,217,114,102,107,18,
78,149,54,229,163,29,114,190,248,167,158,227,101,204,28,47,107,142,227,5,177,74,83,230,
120,89,27,112,188,240,246,0,117,195,183,227,158,79,224,196,240,88,199,129,179,33,210,63,
150,113,191,156,54,98,2,238,184,230,204,208,160,103,165,198,153,116,71,15,165,81,207,107,
237,127,123,174,147,240,21,3,206,134,130,57,27,98,196,203,40,229,100,128,37,230,139,132,
147,65,236,176,173,134,134,253,125,65,77,94,129,152,25,120,90,116,12,7,7,183,248,211,
145,106,64,152,100,138,184,101,246,144,30,128,226,4,197,35,166,12,8,143,168,247,92,13,
48,155,254,251,194,95,30,25,124,81,140,216,43,178,255,195,117,125,197,107,131,180,147,230,
63,0,161,28,212,157,221,139,28,89,21,192,171,46,125,171,160,138,34,233,154,233,153,157,
56,77,22,9,193,157,247,125,86,118,65,101,31,151,40,155,188,172,3,113,137,141,73,179,
248,34,107,166,38,248,176,104,72,203,40,186,152,145,172,33,36,67,166,17,223,124,240,111,
80,196,191,192,191,197,243,125,207,173,238,121,244,193,130,219,221,213,31,51,247,158,251,125,
206,239,220,243,63,251,231,47,203,12,185,78,84,54,236,142,244,14,247,240,184,110,182,111,
190,53,62,181,216,73,128,69,133,60,28,64,16,8,254,70,210,110,34,90,141,38,21,138,
51,212,77,3,154,172,128,217,130,199,29,92,249,225,98,74,255,7,162,92,61,60,36,108,
59,13,229,195,159,41,71,52,201,87,13,114,219,168,254,36,122,80,172,216,100,203,72,103,
198,131,194,18,79,70,78,73,231,106,101,165,201,130,137,220,25,152,234,59,65,38,64,51,
181,115,48,99,84,90,255,243,153,227,182,143,7,228,160,25,222,174,147,117,172,14,165,68,
11,180,19,20,121,125,1,125,9,84,4,165,232,106,145,161,17,216,24,222,135,212,8,185,
221,105,30,91,10,238,136,20,50,198,32,68,72,135,129,109,246,104,0,181,247,205,25,193,
194,123,123,55,225,1,0,98,151,203,133,246,189,226,253,97,233,78,118,229,193,5,177,75,
54,5,145,9,87,150,8,186,16,7,124,161,10,240,170,2,106,161,67,247,3,176,132,160,
98,0,89,231,186,3,68,151,241,11,208,202,86,202,155,195,208,85,232,140,132,211,233,244,
166,132,81,165,183,209,0,185,63,99,182,249,230,254,204,179,217,77,226,203,205,112,133,137,
241,114,138,82,83,50,160,45,121,85,67,176,30,133,136,226,65,202,25,198,161,202,102,198,
22,105,44,8,140,0,3,6,145,206,19,252,125,213,50,55,79,150,189,72,134,32,9,84,
20,105,168,98,156,73,21,107,232,11,215,243,81,178,132,54,131,116,247,144,208,134,219,25,
122,32,123,214,188,207,120,243,115,155,116,86,82,24,75,181,112,218,80,32,132,61,98,102,
78,101,196,25,177,106,197,156,123,68,203,96,186,43,112,34,197,19,33,139,9,12,64,72,
255,138,6,62,179,2,209,201,208,97,130,216,118,80,57,136,107,2,80,207,136,61,203,130,
86,201,11,168,240,126,103,15,12,248,59,72,55,121,22,88,172,197,59,169,80,31,175,173,
80,47,0,195,139,88,69,148,176,19,146,197,140,9,103,68,157,235,132,161,240,169,253,132,
250,219,161,249,145,99,184,217,199,193,38,110,92,157,66,126,75,236,174,240,1,180,66,232,
211,97,130,109,82,40,231,41,19,206,27,38,134,94,81,202,156,18,1,132,18,30,82,41,
62,176,237,252,139,213,10,26,91,16,79,0,52,194,161,225,175,172,137,162,103,181,176,143,
36,80,8,246,196,202,119,126,91,94,225,123,21,7,224,104,115,31,106,32,180,17,212,198,
202,64,54,116,154,237,95,40,239,189,47,197,158,203,54,114,231,41,219,193,200,207,119,33,
179,2,254,67,29,48,117,29,98,200,141,59,100,118,40,50,229,148,242,41,228,179,65,40,
179,52,187,10,71,175,134,53,151,152,180,229,4,91,98,50,125,45,219,177,9,147,230,55,
174,21,252,254,181,182,219,184,166,14,115,197,141,211,14,167,138,128,145,235,82,144,251,235,
207,172,80,167,199,167,103,167,127,129,70,21,118,72,55,21,69,225,230,44,38,18,22,75,
169,157,116,64,181,123,170,73,153,132,95,194,125,84,145,22,201,212,175,221,189,161,173,149,
236,98,104,68,199,210,76,152,79,238,48,180,246,180,51,86,213,239,60,51,120,151,117,0,
220,244,180,101,221,63,191,97,124,242,114,185,252,199,35,211,126,73,170,197,110,84,143,34,
77,4,7,94,39,6,133,230,209,192,200,7,225,55,56,162,34,111,9,172,110,57,225,97,
171,40,24,154,48,34,115,194,5,227,36,5,232,197,43,0,159,225,97,42,122,67,237,54,
70,150,78,141,62,22,42,85,193,235,59,235,27,111,172,202,86,195,106,245,235,213,143,16,
44,247,73,150,91,141,209,34,9,219,201,14,96,223,184,58,114,186,233,192,252,87,0,168,
12,163,53,97,23,216,109,170,82,136,82,228,111,19,35,46,253,190,31,183,61,213,50,210,
55,141,49,254,228,124,97,83,205,114,248,251,137,120,51,105,26,43,99,54,232,97,211,2,
180,70,13,55,68,14,139,41,27,108,95,19,196,163,81,3,13,16,104,33,19,31,147,176,
204,87,163,232,42,177,10,226,215,240,251,148,208,73,72,160,233,134,24,30,236,41,46,16,
125,67,31,166,118,40,36,245,204,18,96,61,90,206,7,207,23,230,221,246,254,234,211,19,
241,216,18,26,190,209,29,130,233,187,242,160,118,208,194,58,246,34,163,148,136,110,62,102,
147,102,142,138,12,244,170,109,146,182,86,82,217,137,249,40,43,152,113,109,34,134,130,2,
105,81,130,124,160,83,225,220,90,37,8,184,237,152,139,54,58,26,95,102,37,103,60,90,
18,181,86,180,23,239,237,105,218,51,219,241,226,98,189,190,173,19,212,215,195,78,126,5,
130,200,209,69,171,80,128,53,87,255,40,23,99,126,0,22,37,64,94,227,208,133,249,173,
17,15,174,27,175,79,25,57,133,139,101,46,226,106,52,40,2,169,240,5,173,82,99,233,
188,38,48,222,19,134,113,130,166,14,63,157,40,181,66,85,174,114,66,128,172,109,137,39,
115,142,117,94,41,137,162,152,165,36,92,100,113,182,112,240,244,231,183,249,84,43,78,136,
164,58,24,149,16,11,160,131,139,80,228,0,194,216,250,195,147,32,187,198,212,141,243,158,
24,119,238,132,251,26,91,61,70,24,177,168,184,248,4,146,180,173,137,37,109,199,60,104,
226,207,81,107,24,98,50,67,84,28,205,73,81,108,102,78,185,181,42,255,219,10,85,93,
181,14,60,205,21,70,142,176,102,14,88,205,42,248,90,36,247,224,205,229,218,246,30,195,
48,124,253,159,164,138,215,193,63,131,210,167,14,55,13,136,90,55,81,200,155,68,47,153,
218,188,228,147,196,235,228,233,22,125,12,53,103,2,119,210,116,177,132,148,204,245,130,165,
227,196,83,216,225,232,133,136,181,230,143,2,108,236,112,64,81,202,167,112,35,166,98,83,
156,215,99,233,99,81,218,147,137,51,37,108,146,226,154,69,0,162,242,212,191,187,184,184,
80,77,254,143,63,125,184,26,126,225,116,169,12,84,211,110,100,58,221,0,170,167,35,160,
26,209,144,128,64,117,195,139,7,209,33,170,204,93,176,160,76,51,236,120,50,186,29,131,
109,170,220,86,155,125,29,183,0,213,142,135,244,254,82,18,28,41,11,251,100,138,14,249,
200,17,162,200,132,10,161,222,180,238,4,158,116,144,109,53,82,240,83,135,73,82,54,135,
91,153,19,41,60,70,207,206,126,228,81,6,91,92,86,108,188,190,248,234,226,114,161,171,
148,99,104,211,195,111,64,55,42,94,3,186,78,217,25,69,158,66,233,17,8,45,87,22,
210,13,203,202,145,3,163,182,85,107,227,245,230,161,254,49,6,31,76,84,29,33,107,181,
35,149,182,16,74,163,75,173,177,175,124,232,213,205,120,127,73,188,77,205,0,116,77,104,
122,163,114,174,88,121,33,135,191,37,72,215,162,120,91,93,52,52,244,18,116,6,79,45,
123,88,59,232,153,37,77,59,103,128,158,123,242,24,64,199,74,156,147,65,224,54,87,241,
46,145,135,214,231,151,223,189,132,241,228,72,135,147,147,227,229,95,135,140,128,134,196,140,
186,129,223,181,167,157,251,49,207,105,65,192,252,16,203,145,200,212,176,84,199,80,122,10,
90,151,103,76,64,102,49,14,99,116,173,155,249,116,231,69,196,53,92,43,103,171,198,215,
60,108,71,28,135,92,141,74,60,187,38,35,196,115,22,133,148,198,156,40,193,61,58,78,
161,171,188,177,201,0,108,141,253,23,72,23,5,82,131,157,99,23,117,173,4,181,129,4,
116,171,254,3,51,174,154,94,70,119,90,70,64,66,218,9,145,91,86,48,157,47,154,75,
0,212,173,106,134,225,25,243,207,53,33,100,214,170,204,117,197,119,15,36,71,3,123,234,
59,247,94,225,158,5,53,71,167,230,166,206,67,247,40,29,155,162,146,20,25,253,156,8,
175,178,52,116,221,41,124,157,181,112,51,78,90,200,109,158,238,11,99,72,35,115,62,142,
153,13,215,208,177,24,213,117,163,211,4,90,150,128,42,98,0,163,3,242,181,202,66,75,
112,140,49,47,94,119,142,153,37,23,197,222,209,208,188,206,102,30,186,39,150,189,23,22,
122,214,243,74,95,144,218,203,47,159,60,184,255,147,181,226,100,167,63,59,253,213,114,200,
15,40,216,25,173,70,116,19,18,67,157,0,218,114,27,39,84,186,184,86,50,21,20,33,
91,11,17,30,185,137,81,234,80,198,55,219,152,35,19,163,42,243,131,27,227,97,0,47,
65,132,152,10,90,50,146,73,45,57,103,161,48,65,141,85,23,2,137,106,103,45,137,145,
69,52,62,77,67,180,176,111,186,209,14,11,117,136,216,43,210,82,122,95,210,129,98,148,
79,214,111,255,184,56,63,255,72,69,251,226,201,48,16,164,204,222,99,17,189,199,92,108,
194,38,197,37,102,187,121,206,204,229,171,108,107,89,30,134,12,9,6,79,226,29,185,159,
9,70,94,48,98,88,142,184,89,5,211,53,58,100,146,124,57,14,178,90,102,224,114,57,
6,151,115,110,178,204,62,183,60,90,201,42,57,61,161,50,151,78,197,93,165,2,177,63,
32,252,234,149,235,141,120,41,226,131,22,209,160,102,14,106,137,100,51,174,121,14,27,82,
252,194,139,125,134,154,15,129,198,4,84,233,29,154,195,95,46,190,121,121,124,247,252,232,
109,26,172,126,58,124,49,36,159,65,78,172,198,6,158,25,42,15,153,230,58,11,133,83,
111,240,41,193,5,167,22,79,154,224,220,166,29,235,226,36,42,134,17,210,238,143,128,177,
109,8,153,213,119,24,81,100,238,228,128,224,164,95,10,182,170,48,185,88,233,249,92,235,
145,55,45,202,155,19,141,35,141,176,198,5,178,198,48,206,207,188,151,99,223,144,226,164,
54,255,102,172,11,248,17,214,40,82,144,168,158,237,64,222,29,252,176,17,222,152,212,87,
103,103,71,175,47,47,206,95,189,22,93,200,114,160,107,188,52,28,197,173,53,252,38,122,
191,5,82,104,1,158,26,81,17,7,121,130,86,129,174,175,77,190,249,202,154,96,222,80,
51,88,49,166,216,206,27,160,99,26,202,69,247,84,142,64,116,215,182,37,151,194,214,25,
192,152,77,242,85,235,230,1,110,117,249,246,233,29,160,9,133,2,206,209,97,228,188,107,
110,43,133,75,8,131,55,99,116,248,245,250,232,242,205,226,222,47,109,82,94,254,109,24,
190,141,184,48,129,163,146,124,220,212,198,235,7,71,238,190,230,156,42,145,90,107,252,57,
209,194,117,244,80,106,36,42,184,137,140,159,246,189,168,123,241,61,140,85,152,252,145,28,
52,95,102,35,126,50,24,150,91,144,239,184,193,139,133,28,188,202,231,242,140,76,117,113,
242,194,166,83,83,98,37,248,137,241,4,231,220,74,142,175,32,224,224,233,96,26,154,96,
147,10,68,100,237,233,96,44,243,254,140,168,90,166,131,113,2,106,68,221,244,242,105,243,
195,187,235,123,229,117,85,171,13,143,78,150,31,14,171,47,224,108,16,20,106,63,34,128,
179,251,62,191,239,51,248,23,80,76,248,167,1,95,97,38,67,138,26,89,35,21,108,206,
222,68,5,215,234,180,96,56,124,110,30,142,233,208,135,102,83,86,158,186,174,198,216,201,
6,169,27,61,143,109,29,66,76,160,247,158,127,185,190,163,147,214,64,131,194,211,167,43,
65,110,211,101,183,84,184,94,153,84,92,154,32,102,128,119,104,206,196,139,72,213,62,74,
8,77,16,64,130,254,131,53,185,176,49,221,142,16,178,152,129,101,213,38,87,179,237,70,
17,220,13,254,86,49,168,187,229,123,223,49,141,234,247,143,251,225,223,199,90,174,153,241,
181,84,48,0,108,249,166,151,205,163,10,0,43,141,152,124,73,227,110,148,77,20,142,209,
218,18,105,141,90,123,171,155,49,93,68,2,40,141,168,180,38,37,223,94,77,223,123,162,
122,174,229,191,78,102,46,11,179,122,27,179,127,53,40,126,53,175,148,177,148,99,144,86,
21,43,157,64,144,50,110,50,80,171,52,195,39,139,63,188,10,73,237,4,10,119,206,97,
196,68,88,222,70,86,116,191,230,0,188,122,51,212,178,125,42,136,186,229,44,94,133,88,
171,190,72,41,43,17,244,20,209,95,0,102,145,72,69,118,214,148,208,199,107,50,180,225,
74,101,120,246,236,217,106,117,190,223,35,43,155,120,84,191,144,48,7,183,43,162,197,251,
88,201,25,37,25,242,205,79,184,18,99,245,62,47,22,16,195,123,162,217,73,44,138,41,
43,10,220,17,107,123,240,141,70,141,49,52,129,24,126,241,118,247,236,182,84,210,117,168,
164,23,39,39,136,159,2,143,218,8,143,218,231,142,96,57,116,171,48,75,29,179,181,115,
244,237,47,239,143,209,215,7,107,227,184,193,83,114,199,201,24,72,139,32,218,193,38,68,
123,255,214,217,145,153,116,95,44,151,131,250,63,227,220,216,231,132,178,69,88,87,110,54,
27,108,156,143,68,176,175,36,135,7,14,127,152,20,135,85,155,159,108,145,112,114,179,167,
9,83,219,207,167,29,114,181,140,136,234,49,56,247,159,255,224,43,195,64,134,223,158,174,
78,63,198,206,225,73,85,18,250,168,217,39,133,70,190,255,213,162,152,34,147,53,143,157,
210,143,7,185,216,110,221,185,247,244,150,145,76,255,124,244,243,15,151,199,220,172,107,106,
214,8,118,110,165,78,83,75,142,73,251,107,123,110,235,125,94,82,2,240,226,104,150,65,
178,106,22,254,224,179,143,140,185,124,120,122,60,252,9,104,62,70,74,161,198,145,178,236,
125,62,154,108,65,26,44,184,125,194,164,106,3,141,227,182,37,139,132,227,141,230,96,91,
181,70,155,60,63,50,187,193,233,240,61,92,191,137,248,246,81,132,230,253,192,238,181,217,
30,177,112,39,160,201,169,96,166,5,119,10,166,148,103,159,163,124,162,171,66,154,181,221,
201,189,230,160,152,78,236,101,243,244,156,4,11,185,12,6,24,253,62,161,189,168,253,225,
6,169,100,44,192,202,112,104,210,65,219,77,14,167,215,38,115,68,73,39,114,164,30,157,
124,83,76,10,231,191,57,41,140,138,77,91,248,72,161,174,35,84,212,65,209,19,5,203,
243,60,204,130,136,9,71,231,177,128,98,114,125,2,78,220,59,208,154,47,238,93,88,215,
45,30,62,126,204,196,225,220,32,76,60,133,7,44,112,176,1,37,242,18,44,197,240,94,
217,195,251,29,36,224,234,251,16,230,251,72,116,151,229,28,204,114,58,180,224,89,115,69,
32,136,181,202,32,214,174,239,114,58,146,103,43,109,146,189,107,156,174,129,22,151,175,210,
198,247,49,34,44,115,36,111,33,71,243,67,207,176,226,53,237,20,88,65,74,116,210,238,
66,70,15,231,192,152,206,141,187,4,91,227,33,172,62,14,25,39,5,203,42,20,8,24,
83,252,78,123,232,254,169,35,88,31,3,191,58,109,231,238,143,224,95,5,190,102,222,11,
4,59,237,230,219,46,97,88,15,149,181,197,220,237,58,126,181,152,124,43,89,202,78,73,
254,66,167,114,65,160,8,64,168,94,187,198,116,42,64,182,45,0,199,176,43,165,164,54,
244,91,133,163,83,63,31,11,152,115,48,198,73,119,29,78,218,229,56,169,76,72,94,221,
176,196,190,90,111,81,23,58,117,96,85,95,205,135,234,240,242,242,221,39,57,16,233,109,
228,113,147,206,204,52,64,96,220,220,5,20,171,211,201,160,248,63,188,254,11,192,27,212,
157,207,111,28,73,21,128,167,75,83,221,161,155,150,215,61,158,140,157,216,36,138,96,229,
245,21,254,0,132,32,135,32,132,19,45,28,56,108,226,176,72,36,82,98,89,228,186,99,
203,2,36,54,90,203,32,64,172,181,145,44,20,66,226,195,30,184,1,18,127,27,239,119,
189,170,30,16,87,188,174,196,158,204,218,221,85,213,221,85,245,190,247,213,255,250,177,138,
14,189,65,110,224,36,252,253,175,63,224,117,250,9,71,22,69,28,8,212,11,28,230,66,
140,12,110,14,112,125,122,80,18,189,179,9,198,220,203,96,204,153,4,107,32,161,15,164,
92,17,221,101,65,153,17,104,16,88,239,168,1,196,132,53,143,26,195,109,104,209,83,95,
100,223,219,239,128,159,223,15,67,30,86,7,71,91,130,51,19,22,185,60,38,44,178,65,
134,171,38,81,2,222,212,92,68,172,226,33,16,197,39,233,166,29,56,152,75,5,227,145,
235,20,249,235,234,117,68,33,17,53,132,213,124,70,33,185,192,175,158,225,140,113,3,68,
169,40,72,166,131,97,135,237,204,187,95,1,174,182,39,228,151,207,25,87,163,17,14,45,
184,113,244,0,120,47,89,136,209,245,38,121,130,244,50,231,167,128,61,18,145,12,106,130,
114,56,54,128,180,182,53,57,169,88,188,11,143,24,202,214,66,120,111,128,52,0,240,16,
215,83,149,80,227,94,35,192,20,137,117,151,64,77,52,214,110,43,175,124,158,196,126,147,
131,195,91,55,129,145,212,178,184,62,147,81,39,161,94,178,168,222,98,204,35,178,5,217,
177,155,60,241,129,118,235,200,254,72,191,187,71,242,22,149,161,113,0,60,163,135,185,36,
30,55,113,155,24,35,166,160,251,132,110,111,136,25,66,43,160,231,174,103,70,138,11,154,
105,113,223,11,48,238,222,194,111,182,136,225,132,130,254,93,56,155,213,44,103,242,4,163,
96,153,184,71,82,186,6,214,160,186,37,100,198,41,176,125,123,204,99,160,26,220,166,227,
89,163,99,90,39,167,92,135,28,29,24,11,241,10,155,70,60,238,32,83,89,186,109,73,
108,159,199,38,184,14,9,9,15,242,236,39,248,14,221,193,80,33,200,183,226,0,0,40,
90,228,56,23,216,221,241,251,76,87,52,120,62,245,194,30,180,255,74,128,170,156,84,164,
140,114,6,57,225,236,178,80,36,180,146,64,51,3,162,52,24,46,220,0,42,21,178,58,
166,96,229,5,53,111,91,147,100,113,154,166,88,114,203,172,145,186,39,147,9,128,156,202,
114,98,33,142,115,173,51,125,173,12,14,201,115,69,90,209,46,97,74,116,233,82,208,125,
152,105,64,88,217,78,124,29,176,207,235,122,179,186,188,186,251,185,94,187,159,157,157,157,
125,249,53,218,47,116,231,38,148,77,248,107,147,20,217,174,40,150,139,77,137,197,146,20,
162,250,39,252,124,161,209,229,7,98,29,34,158,32,182,20,6,235,52,164,77,90,22,2,
102,166,232,72,214,244,58,21,190,178,176,22,61,188,237,144,18,177,136,139,124,162,23,206,
225,243,231,5,107,43,25,72,145,145,206,232,214,160,39,106,181,136,193,139,25,208,32,30,
88,34,140,113,172,214,40,8,84,109,227,84,70,48,78,165,35,197,185,235,188,187,126,25,
26,142,19,67,239,237,236,58,180,203,12,117,144,215,18,133,122,97,76,206,43,120,58,220,
88,207,128,134,216,8,87,75,5,15,60,134,148,105,92,229,6,23,93,28,105,132,77,240,
76,130,222,112,35,145,145,204,119,86,33,27,118,169,181,21,135,168,83,162,33,241,180,42,
33,33,17,81,26,20,126,52,208,174,110,184,16,170,214,205,180,71,73,81,190,243,209,133,
241,5,147,87,175,254,121,180,68,248,12,158,9,20,65,154,69,151,175,38,83,17,147,106,
81,244,144,110,121,24,25,81,242,177,214,177,54,138,103,107,188,192,233,176,57,88,90,177,
127,114,90,216,110,70,20,228,26,247,42,250,111,72,84,39,78,148,77,146,172,139,0,45,
222,11,148,198,133,162,39,115,249,233,211,215,250,245,223,150,94,190,91,72,120,169,73,103,
101,210,117,244,11,30,233,236,67,146,205,181,230,79,108,18,24,103,204,5,46,212,98,124,
160,37,140,161,195,38,170,196,146,78,73,57,154,147,87,9,88,8,39,134,224,241,148,254,
86,0,148,28,109,52,132,31,121,131,73,12,61,112,1,120,196,100,208,159,95,89,138,199,
242,239,251,30,249,220,216,24,230,122,122,138,181,6,55,199,76,217,62,73,79,43,177,201,
206,144,202,214,54,104,38,156,11,1,74,186,211,43,43,201,98,209,96,150,81,23,198,153,
74,184,48,8,95,73,239,151,211,133,155,38,148,122,164,88,78,245,192,157,0,78,117,238,
145,202,93,93,37,121,151,176,209,253,131,47,190,96,175,178,249,28,55,240,220,55,224,253,
244,55,148,38,91,209,138,161,73,193,135,194,149,102,59,25,116,116,254,90,7,121,52,139,
252,179,232,94,197,180,44,36,79,84,213,59,17,25,171,98,122,154,141,133,41,154,53,130,
178,181,84,153,56,225,116,18,219,19,179,50,168,77,212,176,210,110,132,149,82,46,206,80,
37,1,189,97,165,199,223,56,198,123,77,240,185,222,41,64,72,55,162,255,4,249,166,218,
232,24,167,132,57,102,219,58,224,179,235,19,69,89,39,166,76,157,179,34,43,108,77,40,
70,94,113,58,127,73,73,171,168,240,20,17,154,126,202,214,122,126,84,138,71,149,42,192,
121,93,45,112,152,100,197,156,8,100,164,183,81,167,115,42,215,55,181,255,65,173,88,181,
92,126,200,140,45,12,4,24,135,173,202,245,10,229,187,131,121,3,205,58,221,52,237,152,
103,247,95,54,37,241,163,248,100,43,8,101,171,16,30,173,44,235,181,100,146,211,94,160,
84,246,200,243,90,46,214,84,12,226,25,132,55,76,117,133,215,85,134,220,250,83,68,185,
76,48,183,102,203,100,222,220,213,160,166,180,184,81,249,254,149,171,181,15,225,177,221,130,
147,118,101,180,191,154,164,199,179,57,217,125,136,53,58,209,111,6,108,167,59,104,166,247,
245,44,170,131,167,106,38,197,90,131,82,13,76,45,246,125,210,46,105,9,213,93,151,105,
174,245,123,255,254,222,67,172,249,218,167,231,80,123,117,47,251,123,85,39,201,44,190,200,
168,237,245,143,160,243,221,145,26,123,0,121,6,15,151,158,74,197,91,61,205,29,161,51,
182,26,64,246,70,111,118,51,54,158,205,25,9,3,147,33,185,41,220,226,190,234,237,79,
178,245,226,206,23,242,138,213,36,211,118,174,102,117,233,218,137,96,157,46,214,40,234,85,
53,239,106,184,212,90,242,0,107,255,226,199,111,46,20,13,154,28,60,120,116,116,248,195,
195,101,150,23,192,117,163,211,107,204,46,67,179,56,213,147,32,86,142,11,229,53,147,140,
9,197,29,88,156,133,36,52,6,226,90,93,230,84,125,162,120,27,131,24,125,191,133,215,
8,83,108,69,216,218,90,18,145,95,239,87,129,174,153,143,203,203,209,87,151,255,23,145,
178,37,13,98,157,93,173,196,137,218,230,9,204,138,94,147,224,251,221,55,111,236,193,255,
224,112,185,246,27,221,235,102,165,89,183,37,163,33,141,253,229,18,227,108,71,55,194,137,
154,127,36,21,40,213,24,116,184,147,28,37,236,109,27,7,56,25,18,197,102,34,119,171,
244,205,216,56,151,177,93,224,126,74,214,230,55,139,244,7,37,214,80,73,132,40,237,181,
209,142,119,196,108,196,218,205,223,32,198,216,21,94,162,54,65,163,141,65,163,99,83,174,
180,192,224,167,158,148,121,227,160,81,252,184,35,217,82,247,222,189,187,208,187,230,179,163,
191,30,47,151,35,204,218,9,118,112,49,96,150,95,197,212,17,135,92,6,154,238,150,9,
152,48,146,63,69,220,36,11,91,188,25,230,164,172,28,186,136,147,170,24,141,39,205,28,
199,81,81,64,51,177,186,136,140,234,90,145,6,21,140,29,51,214,157,212,73,163,210,57,
81,42,76,105,105,76,115,18,143,196,144,134,156,33,109,50,134,52,40,214,140,151,66,178,
232,226,2,20,96,135,76,203,17,206,82,56,141,231,202,144,106,139,113,75,253,236,221,222,
239,211,243,237,91,251,15,63,58,62,238,251,34,157,161,23,183,143,72,118,253,136,208,104,
94,167,197,181,123,174,139,174,249,55,68,227,166,12,156,171,242,153,144,123,156,230,59,206,
248,85,225,144,155,46,203,127,207,183,9,137,153,166,53,191,80,29,68,106,243,60,121,185,
14,97,4,145,226,126,20,145,1,82,134,72,189,117,89,228,216,153,84,183,23,169,110,95,
88,116,29,67,58,120,177,46,94,85,74,0,99,195,125,133,213,32,23,191,124,114,127,79,
19,59,142,15,247,63,90,30,30,47,95,188,120,225,7,56,120,120,182,146,133,183,55,239,
161,46,134,244,166,254,76,222,239,42,120,158,173,42,189,157,35,176,180,32,79,29,145,90,
25,25,65,207,165,58,103,20,162,248,138,67,90,198,79,33,48,226,16,161,8,147,136,218,
91,220,49,34,120,237,45,101,191,194,241,227,149,172,207,40,188,38,113,181,223,63,195,76,
105,156,73,140,135,77,42,3,21,134,135,190,253,244,201,91,184,14,238,202,131,248,225,131,
131,229,193,99,174,65,88,145,110,100,85,218,221,127,136,160,110,53,228,156,49,105,25,147,
233,121,66,234,235,249,88,209,123,47,75,210,51,136,252,27,151,68,163,234,142,87,27,57,
243,150,91,161,75,45,148,183,25,139,147,155,89,221,49,187,230,77,180,93,165,52,105,52,
69,46,89,167,213,143,53,34,75,187,10,177,107,114,81,203,2,9,161,194,21,145,185,189,
78,176,34,47,171,146,69,26,194,135,91,160,11,64,202,151,120,223,197,130,177,95,89,143,
218,251,195,111,111,92,109,41,242,187,60,59,91,46,239,223,23,114,116,166,76,150,45,250,
207,209,142,59,99,137,183,139,98,227,62,112,158,91,43,35,78,41,213,181,68,220,44,30,
92,249,71,189,67,168,61,89,154,185,111,61,158,147,93,52,49,10,45,89,249,36,147,192,
4,41,99,216,49,228,204,75,151,43,242,235,50,135,137,66,95,72,141,2,162,57,108,206,
131,219,222,136,67,63,24,21,128,74,87,123,45,4,3,6,70,174,251,1,49,67,173,243,
197,38,127,208,8,235,252,143,87,39,127,121,243,233,83,161,120,159,253,224,251,192,141,61,
246,162,61,124,88,64,117,71,18,18,115,201,52,86,254,145,170,99,41,231,100,139,206,53,
138,59,221,13,84,57,48,103,134,78,51,153,163,192,168,42,67,80,233,118,101,181,167,220,
138,127,72,56,63,153,105,112,3,187,229,178,107,47,196,50,7,61,134,232,30,235,78,199,
103,108,157,77,3,100,10,229,166,232,20,123,70,71,186,72,105,231,226,54,197,49,42,250,
104,225,85,49,70,87,65,167,58,112,115,153,71,48,6,7,120,115,164,134,200,37,183,223,
229,40,76,187,251,246,234,158,110,81,119,112,246,236,240,59,143,191,135,213,205,101,192,94,
223,150,105,31,141,109,50,147,180,180,105,30,10,11,66,156,27,53,83,199,41,54,15,50,
113,162,53,37,199,38,14,151,17,121,108,162,37,22,140,82,7,202,151,156,124,214,131,16,
77,102,177,31,227,80,153,202,214,191,144,201,252,28,60,85,143,16,42,3,75,233,83,129,
82,45,64,99,26,68,234,153,95,232,185,4,156,82,179,84,152,227,223,146,103,83,89,192,
155,244,185,184,41,43,4,237,233,181,95,255,74,215,246,159,61,253,233,249,73,221,22,158,
216,2,25,45,181,177,64,30,54,84,171,236,243,156,47,12,225,29,24,64,212,129,81,75,
82,220,54,121,181,29,148,158,121,180,125,84,59,198,108,39,177,84,79,185,227,53,251,198,
242,86,121,239,25,94,98,188,108,79,79,239,77,116,137,241,132,159,214,181,127,0,100,26,
2,71,145,154,160,151,58,146,138,75,225,27,202,245,130,30,72,24,102,27,197,139,27,8,
30,205,31,94,30,31,117,235,210,57,61,151,121,19,235,184,90,216,106,212,177,116,3,237,
22,122,149,106,145,165,178,189,112,109,247,68,79,58,163,70,19,52,218,42,66,138,39,39,
96,236,66,197,172,96,140,11,11,41,121,58,137,207,245,8,101,239,206,197,166,245,104,83,
8,109,176,206,187,10,93,128,149,87,103,160,155,14,139,100,224,84,92,243,189,143,111,159,
104,151,253,228,240,39,159,45,220,49,46,218,16,70,149,233,177,208,88,215,105,67,163,180,
12,231,145,122,53,25,220,190,58,49,183,237,241,240,146,127,60,195,111,139,97,5,60,158,
140,157,25,19,106,25,124,113,21,107,149,192,181,196,136,198,66,3,203,213,2,179,77,100,
64,183,68,218,169,213,241,118,242,232,244,82,15,243,96,49,23,242,115,49,176,137,52,102,
228,103,137,213,134,164,105,143,126,55,143,146,84,246,52,103,54,27,78,54,24,133,25,24,
80,237,161,193,214,147,49,117,119,114,126,91,136,139,233,228,253,199,47,189,67,20,202,66,
182,16,9,205,136,213,204,14,200,46,126,155,216,229,44,166,241,152,202,98,42,44,37,97,
134,175,223,57,111,45,206,252,242,155,142,138,228,237,61,178,248,12,76,23,209,129,15,181,
162,200,99,209,208,41,95,179,36,55,157,99,222,145,155,163,252,193,110,180,98,105,171,149,
5,169,169,180,38,180,60,208,96,68,106,14,70,98,189,119,114,177,247,59,213,153,157,29,
44,125,108,124,100,124,107,252,22,72,113,52,161,28,95,200,171,246,86,40,196,168,25,209,
137,244,222,78,134,81,242,7,4,185,119,40,222,125,75,13,59,211,15,78,76,255,246,143,
67,113,231,82,217,161,158,107,25,207,230,170,115,221,34,228,240,38,126,2,34,13,21,163,
4,154,6,221,235,27,127,50,93,221,47,222,255,106,159,37,0,247,224,140,92,52,112,168,
138,81,110,249,243,238,93,238,117,202,211,180,29,16,109,83,156,156,247,228,224,54,118,82,
30,96,229,193,106,66,33,215,147,193,86,31,72,237,85,154,39,226,21,225,58,239,14,38,
139,225,129,64,95,108,160,102,26,27,79,84,60,94,31,239,141,100,55,192,145,116,218,175,
46,100,233,167,9,235,140,114,35,220,214,99,181,253,35,247,78,109,16,187,187,179,5,38,
71,184,33,129,64,115,13,78,133,24,205,14,37,152,34,42,53,219,143,252,49,18,151,70,
156,111,224,232,120,128,95,80,239,56,73,105,212,134,208,203,169,183,45,132,82,167,115,23,
7,32,155,131,99,33,147,189,238,236,49,68,166,42,210,144,110,128,134,20,190,32,165,143,
109,159,56,157,122,37,169,106,73,225,127,25,152,211,169,183,65,124,27,118,182,176,196,10,
93,159,70,112,86,72,112,118,142,224,228,246,234,11,127,37,182,251,150,123,205,200,177,63,
123,95,38,130,135,219,157,144,165,27,5,177,217,79,61,177,217,51,89,58,248,139,171,159,
84,0,109,78,182,1,154,216,54,96,115,139,128,205,169,3,54,63,126,155,196,141,207,143,
161,197,64,237,219,173,23,6,80,5,50,187,62,3,50,251,109,181,147,222,82,83,39,140,
155,176,244,2,111,172,82,58,102,124,38,148,201,10,129,164,195,45,81,59,166,17,191,159,
251,190,114,68,139,192,197,66,153,71,32,237,157,187,238,151,247,184,127,115,26,121,1,107,
177,1,116,2,32,90,117,238,160,252,63,250,248,55,0,179,26,212,157,79,111,29,87,25,
135,103,166,158,153,230,140,70,101,198,190,215,118,98,215,109,85,32,242,178,45,237,10,41,
77,0,177,65,2,135,86,130,13,29,139,5,24,145,171,174,80,133,100,39,18,170,84,43,
8,132,202,34,1,85,9,106,44,199,11,88,35,241,1,96,193,87,224,179,240,254,63,239,
57,119,178,100,193,173,142,157,155,63,238,157,51,115,207,156,251,158,231,60,191,255,157,139,
50,118,71,92,177,193,201,97,223,136,148,18,37,21,53,98,140,182,158,67,58,201,113,211,
254,233,243,168,166,156,128,195,220,131,152,238,3,105,175,110,239,44,54,247,119,183,23,112,
7,160,16,121,253,33,11,160,9,111,236,96,209,131,242,153,2,130,43,48,135,46,96,81,
176,228,40,212,18,135,14,220,153,202,72,32,232,37,43,150,89,142,131,227,39,21,207,28,
16,159,132,47,58,211,191,117,21,1,238,211,125,96,172,248,54,116,0,47,234,224,0,75,
45,219,240,229,6,124,217,199,95,32,119,133,159,152,200,111,22,112,142,23,153,16,68,65,
145,174,100,154,146,9,171,58,138,20,176,18,36,244,122,131,68,37,49,139,240,74,26,209,
174,227,147,5,176,147,144,237,141,36,229,182,209,148,75,236,132,229,38,210,126,250,162,239,
255,197,114,180,11,124,157,174,35,1,11,92,110,30,236,99,91,80,227,215,108,24,147,22,
249,177,196,136,128,72,171,181,52,92,218,39,166,8,1,87,148,99,66,29,137,136,69,250,
252,48,116,178,124,130,175,115,164,22,232,123,179,197,92,37,133,63,149,56,14,236,46,200,
204,136,128,34,192,126,7,248,250,181,96,79,199,112,205,88,75,59,134,105,2,192,109,201,
13,121,198,37,81,99,146,238,133,223,43,148,75,224,78,96,172,177,85,2,172,152,152,191,
35,122,134,149,52,40,201,220,3,95,39,124,152,31,224,203,22,124,1,252,0,176,232,6,
84,135,112,137,96,131,133,37,4,242,177,225,40,214,116,189,247,209,81,35,198,18,96,75,
252,197,70,3,79,128,24,133,222,4,98,20,168,81,148,144,70,98,244,186,30,197,209,41,
190,242,125,185,86,246,129,24,165,55,4,107,51,73,161,137,107,113,149,229,180,183,10,38,
50,116,130,182,73,24,72,241,102,132,109,28,136,120,175,73,183,86,48,78,132,135,225,247,
254,200,98,36,67,138,104,156,132,59,151,170,84,248,120,246,14,0,140,221,210,137,16,146,
150,64,203,140,186,28,190,244,33,158,200,243,5,163,45,47,140,169,255,15,95,97,212,246,
145,72,196,35,131,51,9,141,223,29,153,238,129,24,83,242,106,146,17,177,45,253,44,24,
103,103,120,164,36,162,12,29,37,252,130,57,20,80,204,173,13,156,159,97,225,6,201,33,
143,99,74,161,16,29,13,29,63,45,73,69,215,40,254,39,74,77,142,167,71,48,147,39,
112,76,45,194,243,128,210,195,46,120,28,19,177,75,108,48,60,45,239,219,81,223,126,100,
155,17,87,95,188,234,31,56,32,240,228,244,6,1,153,48,80,108,47,185,44,187,148,230,
80,91,132,51,91,134,51,145,148,160,40,31,92,169,174,9,127,148,146,106,180,65,227,95,
138,115,109,153,186,209,71,120,28,200,234,70,107,111,188,120,160,112,166,66,153,226,227,164,
120,201,129,15,211,12,162,170,68,5,177,168,161,180,191,191,172,126,164,3,241,114,117,118,
79,214,205,75,189,88,53,119,204,74,48,146,26,167,52,166,238,120,35,87,101,96,26,179,
146,43,213,209,152,131,210,152,93,29,150,176,234,7,11,121,117,139,235,75,158,126,13,137,
174,245,59,70,120,221,59,141,152,43,218,77,217,38,81,155,229,32,163,47,99,149,129,145,
158,118,46,20,147,168,75,164,47,11,164,47,203,228,45,191,81,184,249,93,83,8,126,89,
202,96,64,115,5,183,179,175,155,211,108,246,164,152,168,101,217,18,113,211,165,181,133,63,
202,147,103,215,108,211,220,111,191,144,240,240,154,160,204,48,183,181,181,242,154,25,247,145,
50,132,58,147,66,113,213,83,178,102,25,95,8,133,64,154,216,106,161,212,8,92,43,217,
120,231,249,61,26,99,96,36,5,94,111,96,84,113,80,149,163,17,153,157,130,152,1,241,
68,127,85,157,92,234,113,253,235,223,103,25,81,89,251,20,240,181,44,248,12,181,226,245,
44,90,67,105,152,174,100,157,112,89,240,80,216,136,151,103,35,57,109,233,97,148,240,146,
11,108,3,54,19,210,14,12,148,145,146,18,41,230,5,98,150,136,28,234,15,120,114,25,
225,249,51,132,99,55,107,113,153,186,207,231,122,46,50,209,85,10,54,233,179,94,210,231,
233,158,213,68,28,4,239,255,37,238,245,7,205,38,236,3,193,69,242,194,96,127,94,208,
136,65,247,106,78,229,131,211,193,189,40,147,15,39,175,108,192,150,140,87,160,93,31,176,
121,91,42,87,61,140,181,148,255,60,103,185,165,41,153,216,9,207,163,186,242,239,127,246,
208,108,235,124,9,182,61,46,172,145,114,169,3,2,142,153,154,104,163,77,125,236,217,173,
72,200,160,252,64,16,67,212,16,55,193,164,163,136,17,139,234,222,53,66,137,135,220,232,
171,230,162,209,23,72,172,24,53,250,230,245,209,11,23,130,248,229,31,47,78,52,200,253,
157,29,216,213,249,242,223,218,202,75,232,234,181,122,61,31,34,45,200,210,18,121,199,201,
204,20,45,143,44,81,199,174,82,67,32,241,88,3,109,51,96,152,167,16,34,94,171,38,
36,241,110,210,132,206,94,180,177,124,48,91,116,8,66,71,14,248,242,145,140,28,169,69,
39,231,179,199,209,201,57,173,126,247,150,175,244,149,105,34,86,91,213,169,39,47,151,30,
218,155,53,58,225,140,141,118,44,45,230,147,179,37,60,24,139,167,103,155,34,70,45,71,
62,133,245,199,136,228,164,176,187,8,102,147,200,210,88,224,73,83,129,96,58,179,67,141,
153,199,101,220,26,117,117,161,23,246,91,191,138,74,210,178,216,44,121,1,219,152,199,34,
186,164,98,84,181,213,66,131,74,75,178,17,32,226,254,237,26,188,23,102,254,32,203,82,
20,138,148,220,234,145,218,35,82,15,165,120,99,31,85,153,162,9,239,72,135,218,73,47,
231,156,94,210,73,70,55,246,115,189,203,148,168,109,30,112,124,227,231,31,60,142,210,205,
233,91,64,56,158,125,227,253,132,112,28,148,112,172,138,86,198,230,176,94,82,12,73,180,
122,234,139,118,151,23,111,125,183,187,130,119,234,25,34,25,33,220,32,186,77,60,126,252,
210,146,192,180,13,185,15,211,63,49,90,175,79,144,198,62,130,159,86,171,28,189,55,211,
239,75,146,190,121,246,227,227,171,43,245,102,190,255,253,213,217,217,39,67,68,152,233,127,
128,28,242,102,91,70,201,79,178,72,226,60,151,242,167,185,236,53,150,222,89,18,232,176,
197,168,190,243,114,55,239,206,205,57,199,24,214,217,68,21,180,91,125,15,161,177,72,48,
89,0,233,178,222,178,104,248,53,246,88,246,235,247,22,64,79,95,60,172,133,237,117,89,
88,252,57,194,199,50,253,248,199,157,119,62,94,221,97,227,165,179,94,70,50,20,189,173,
37,18,180,220,145,50,105,214,161,75,163,204,107,183,180,83,233,84,118,78,131,197,211,158,
170,142,222,215,146,211,231,67,20,21,208,12,139,77,161,137,205,50,174,45,251,232,211,28,
113,228,139,216,7,216,235,164,52,2,142,240,158,166,61,150,33,248,53,174,8,56,242,25,
96,69,38,3,142,93,51,255,160,197,23,114,205,54,110,132,214,187,6,98,253,77,96,112,
142,213,139,35,97,115,242,246,190,184,122,116,113,174,251,30,239,252,226,22,16,204,47,9,
100,85,235,59,19,59,29,58,167,210,247,173,72,40,227,148,174,166,191,107,215,148,134,23,
74,45,190,117,233,228,69,93,102,160,67,25,81,104,109,44,106,196,4,3,126,191,56,137,
87,186,98,161,203,104,193,136,69,170,191,6,39,199,74,136,197,218,17,139,205,12,177,40,
69,121,222,68,205,21,239,174,82,58,150,126,150,10,147,177,156,208,183,92,122,238,120,186,
97,17,8,163,31,42,6,219,198,248,229,213,201,79,63,189,212,169,213,75,119,206,86,171,
184,55,179,157,15,138,247,143,49,184,155,69,62,16,248,96,70,225,183,146,76,67,156,188,
197,64,248,50,239,252,50,198,163,120,210,97,221,82,89,37,42,63,71,42,228,58,30,234,
191,58,7,12,161,11,59,110,45,98,83,17,1,213,33,174,137,31,1,24,47,28,21,237,
15,65,44,228,98,123,13,49,96,130,212,161,208,217,248,84,32,80,146,146,239,232,238,144,
240,218,173,55,12,218,93,185,157,211,65,234,99,148,35,111,113,12,126,190,211,134,84,245,
106,227,43,9,44,105,116,201,67,223,99,46,20,207,41,214,75,201,58,203,48,119,89,229,
152,41,250,121,141,11,155,87,59,101,37,181,68,236,185,190,163,233,49,150,4,12,35,69,
192,134,248,39,241,29,179,103,217,118,124,187,91,4,247,158,244,51,93,177,98,250,28,169,
87,69,200,170,77,86,119,62,124,243,141,223,24,166,121,244,147,119,255,244,205,227,100,23,
58,23,27,219,205,86,54,14,214,126,130,152,124,72,85,87,51,58,56,184,23,163,59,50,
78,185,34,40,88,137,82,114,221,145,151,245,188,227,54,13,52,115,0,66,186,180,207,59,
31,64,243,73,12,95,195,193,247,233,201,130,119,75,237,127,79,239,17,88,209,65,123,100,
88,255,252,74,113,49,236,86,101,54,121,91,122,17,113,39,217,12,255,181,7,15,206,95,
254,84,42,207,183,239,174,222,182,46,140,15,11,228,230,80,110,191,245,200,93,133,88,214,
8,18,36,234,118,74,104,247,152,72,48,118,136,50,124,165,103,248,170,25,134,79,43,45,
158,225,43,157,25,210,199,212,215,117,42,170,210,77,169,218,196,236,104,118,71,226,37,217,
198,139,131,60,166,76,12,112,139,218,107,197,180,185,11,125,181,171,233,242,30,214,147,135,
204,231,15,159,62,61,62,191,46,239,235,123,15,31,126,118,23,251,10,161,72,128,88,106,
164,245,234,132,106,208,103,243,106,42,191,226,205,119,175,104,174,171,168,132,71,123,29,136,
216,67,182,173,202,166,106,166,134,244,49,243,201,250,184,95,64,215,95,182,150,23,215,182,
107,97,229,76,232,53,117,234,103,174,235,156,208,179,125,122,125,239,183,65,193,89,40,164,
198,0,47,24,50,229,9,136,100,244,139,129,93,44,196,210,201,32,237,41,38,48,83,106,
252,206,194,97,99,208,209,225,230,205,195,81,75,221,247,254,250,93,238,222,177,93,16,131,
186,8,62,88,87,189,202,173,109,54,13,163,251,140,68,54,66,60,212,16,233,59,154,32,
4,38,242,90,211,210,102,30,71,175,57,205,52,140,85,154,115,155,45,184,203,112,220,214,
47,150,148,229,137,239,145,166,227,123,23,10,2,193,213,184,221,67,191,224,119,60,253,96,
7,44,21,253,242,86,89,176,235,213,133,223,140,1,132,93,5,216,105,53,50,122,229,187,
245,254,181,139,226,182,140,46,171,239,125,48,121,89,163,10,26,253,239,48,107,151,177,117,
11,238,71,97,235,138,150,100,140,227,152,178,117,45,177,117,94,121,233,246,3,232,210,127,
188,86,219,156,40,171,114,199,159,49,72,190,69,197,34,71,162,203,122,213,245,243,243,177,
208,98,202,217,39,71,18,243,77,119,35,17,77,210,121,199,107,133,255,64,104,185,176,70,
203,197,161,191,84,194,187,154,199,49,95,72,95,206,91,119,253,22,22,58,213,174,177,181,
48,62,100,62,119,120,254,230,161,169,23,143,166,149,28,250,184,48,72,78,1,186,109,15,
208,89,31,97,191,47,198,53,128,110,238,81,186,59,221,218,225,218,179,182,157,197,1,29,
87,215,196,115,151,233,37,197,219,152,240,40,30,176,219,141,128,221,183,63,42,239,43,171,
49,221,63,158,166,163,41,101,236,92,23,203,44,212,5,166,83,211,85,252,159,157,124,254,
135,198,150,1,191,254,207,34,28,225,63,247,28,93,149,9,10,179,157,221,145,183,157,13,
249,118,243,98,231,207,247,112,150,251,96,208,100,35,172,241,75,77,148,20,14,156,103,68,
219,178,137,181,83,178,224,252,233,163,75,139,158,250,229,219,41,105,183,136,33,12,41,105,
151,185,103,103,174,219,12,221,241,233,0,137,187,176,110,179,203,62,75,141,95,87,72,118,
217,94,206,62,122,23,89,188,168,180,158,83,74,94,110,61,249,208,178,219,166,247,222,59,
154,30,78,106,88,244,180,94,43,180,94,152,137,55,207,211,192,221,9,156,25,165,81,9,
104,171,189,186,30,145,18,125,64,243,169,250,108,215,65,52,175,127,118,248,76,231,113,211,
131,233,221,199,113,245,164,93,139,153,10,109,254,238,169,210,184,239,228,24,214,213,138,248,
61,93,20,82,220,144,51,212,17,202,179,96,225,199,207,46,20,200,59,90,221,216,158,218,
172,83,124,173,44,134,119,105,137,177,245,179,137,90,133,172,57,118,231,79,114,227,11,96,
105,96,31,23,106,70,70,242,188,104,81,113,60,135,228,221,252,225,245,147,175,170,84,111,
250,193,116,180,154,166,105,215,229,148,115,32,175,129,122,224,63,220,94,51,112,183,73,52,
121,30,95,111,184,251,122,92,185,85,53,5,228,219,77,206,246,147,106,249,28,86,229,217,
234,181,57,29,159,62,220,37,249,226,58,186,135,255,203,49,65,247,140,185,180,113,66,71,
6,195,245,164,22,150,108,30,239,251,172,52,15,0,110,207,232,165,71,247,30,63,63,108,
132,115,3,119,197,221,143,243,204,98,92,91,2,107,37,24,51,219,118,127,12,182,29,0,
43,83,29,213,169,90,135,10,103,248,94,34,137,172,171,108,190,91,187,45,128,181,228,145,
215,22,219,173,252,128,13,110,73,141,152,205,140,67,164,178,174,78,46,35,178,193,153,216,
168,35,220,234,72,223,7,139,113,131,44,95,117,180,54,69,218,23,61,110,170,182,165,33,
10,104,89,135,79,81,156,243,61,170,11,253,5,120,95,157,95,209,105,10,111,178,22,59,
170,78,114,156,85,33,222,134,179,80,220,162,25,215,241,241,217,175,119,123,214,32,178,160,
112,79,241,68,91,93,44,44,92,221,150,26,49,123,185,225,64,109,16,30,66,10,57,158,
67,224,29,215,8,64,104,46,136,60,29,156,82,194,111,191,207,194,189,45,84,124,76,18,
199,97,17,0,254,22,254,172,36,150,91,252,145,96,39,140,132,223,6,16,126,125,74,248,
125,244,90,204,52,62,69,38,19,19,205,245,103,12,46,200,28,65,158,3,121,208,24,176,
23,151,7,61,156,231,227,192,81,184,56,7,249,101,126,196,173,57,71,31,46,118,249,56,
235,255,71,68,238,43,51,191,119,252,95,0,212,25,220,157,93,111,28,87,25,199,103,6,
159,57,101,70,35,186,107,175,215,174,99,165,149,82,40,189,66,74,85,46,122,65,36,34,
16,92,129,73,43,106,113,177,107,137,10,34,145,149,211,222,18,231,2,85,33,82,171,192,
69,20,172,130,32,114,163,120,251,17,168,196,7,224,11,240,113,120,94,207,121,158,51,107,
62,0,86,206,218,121,179,103,102,207,156,57,47,191,243,251,191,126,165,135,144,202,4,62,
77,54,255,155,29,241,80,241,199,255,242,25,170,210,240,149,13,255,6,254,255,176,147,87,
106,38,143,54,248,13,151,34,73,154,224,55,66,13,214,84,119,28,210,140,132,155,227,193,
254,236,144,69,3,164,13,108,115,24,245,246,118,11,72,77,114,122,155,48,234,253,13,128,
223,76,1,191,57,253,148,78,172,138,200,169,213,236,83,105,33,199,145,102,208,112,232,221,
98,129,17,21,50,155,180,167,133,247,20,48,159,144,1,63,202,97,156,102,192,239,50,199,
68,175,238,1,185,115,32,117,218,33,126,132,108,29,204,114,88,28,9,242,2,63,35,116,
254,53,242,172,48,44,217,182,156,46,221,184,77,115,13,45,225,77,16,139,155,104,65,200,
8,116,68,24,84,188,159,145,62,150,35,98,94,180,226,112,15,95,100,109,227,217,234,12,
88,56,160,247,230,90,102,73,236,32,72,12,245,175,56,39,132,182,205,235,10,82,75,73,
39,128,217,64,79,65,196,12,17,89,56,237,65,33,193,135,67,126,166,248,52,229,186,159,
42,197,7,163,19,132,207,182,48,104,27,100,137,68,240,245,240,146,168,189,23,217,45,120,
4,192,27,176,96,182,112,136,47,5,249,202,196,52,30,93,160,149,3,228,54,169,10,238,
176,19,17,127,230,128,136,30,136,48,225,171,6,247,212,226,26,6,66,110,120,212,8,128,
240,227,168,223,194,130,211,158,54,56,150,219,228,107,16,111,221,99,196,53,54,123,83,70,
244,246,103,152,192,13,101,95,224,195,109,93,227,79,167,113,119,125,172,167,241,206,106,245,
240,140,216,67,120,251,177,200,121,208,244,15,38,248,196,200,105,11,92,136,148,138,18,23,
158,56,54,56,25,152,185,186,182,5,5,173,137,147,134,211,166,194,86,195,91,237,213,137,
200,90,59,216,241,186,197,25,156,196,179,241,25,97,181,217,161,85,127,40,215,145,99,68,
129,164,196,42,242,60,247,108,23,210,205,182,17,28,200,20,101,38,245,150,95,125,245,16,
143,93,249,60,172,53,18,203,21,24,238,226,99,39,210,139,254,32,6,102,240,176,196,30,
171,19,28,251,14,220,60,120,18,52,60,199,11,141,136,228,192,43,38,152,164,204,113,59,
50,37,77,117,14,206,160,71,98,175,97,250,78,57,60,10,37,150,15,6,213,224,149,19,
60,123,203,226,117,219,38,105,185,211,243,250,73,98,241,62,131,21,231,207,145,190,75,58,
68,161,239,176,40,125,151,108,78,13,87,58,201,192,22,39,67,157,156,39,210,173,202,163,
12,28,166,240,230,1,226,134,27,233,104,214,181,77,94,198,211,25,6,75,182,77,48,73,
121,50,104,74,234,144,136,54,120,105,163,139,140,254,181,222,49,159,175,190,46,163,177,146,
232,93,55,109,140,20,17,57,111,70,246,1,183,146,194,67,17,95,58,243,39,193,120,1,
209,160,86,96,188,80,139,113,11,234,15,57,247,122,226,123,183,9,196,131,133,24,68,214,
236,97,195,81,239,38,53,226,101,134,241,86,171,229,206,200,141,232,195,108,53,197,43,216,
28,40,30,219,114,79,186,64,130,58,49,191,50,145,23,131,154,53,147,194,59,39,70,111,
49,9,5,172,15,135,244,114,151,162,71,163,156,154,229,74,161,28,62,14,112,74,127,72,
227,49,64,16,119,181,244,80,213,234,244,238,188,118,241,74,106,117,87,20,78,75,37,162,
135,104,67,84,140,174,118,37,3,78,12,38,198,187,148,133,225,218,122,103,96,60,20,233,
1,230,85,1,239,85,181,98,141,99,63,32,227,108,64,173,77,208,143,8,101,130,230,188,
137,29,146,35,124,7,208,29,129,119,61,209,107,169,146,45,160,103,174,167,241,239,21,30,
185,96,133,138,20,186,201,145,188,104,104,212,51,14,32,40,179,161,163,97,241,224,5,217,
91,225,240,240,108,20,83,219,42,148,128,73,138,7,103,194,101,135,202,144,88,60,9,139,
103,14,111,202,197,96,104,207,215,107,61,197,197,95,245,108,136,99,143,110,200,24,26,191,
167,51,169,74,70,140,161,113,101,168,156,77,71,114,45,77,236,55,53,60,27,209,207,209,
170,78,190,18,179,93,174,144,162,248,35,76,77,81,60,18,120,186,138,187,181,131,91,86,
38,88,16,209,213,13,144,137,198,75,164,131,164,93,164,179,190,200,54,177,47,72,211,73,
20,98,192,98,246,237,243,201,143,19,150,64,219,108,60,149,210,56,21,162,52,29,200,82,
115,94,171,156,31,41,162,4,157,160,216,178,173,157,206,175,170,18,52,171,236,29,183,138,
112,240,223,218,8,223,141,216,187,1,58,60,187,115,5,66,12,107,183,56,90,175,117,122,
120,245,131,213,98,27,78,16,207,119,155,38,144,154,98,135,98,162,236,122,61,89,67,130,
145,206,208,41,241,200,232,216,214,93,155,69,30,56,58,197,71,217,32,219,138,177,165,68,
222,58,201,223,198,83,36,105,151,37,255,34,240,46,237,106,197,115,33,232,110,182,71,224,
89,26,227,157,167,16,203,234,221,188,236,12,11,7,0,179,84,157,188,139,121,153,195,169,
72,53,226,50,27,110,172,159,112,36,53,99,5,117,74,241,102,15,225,224,46,67,174,4,
76,44,119,188,200,49,2,193,244,247,83,9,240,28,70,250,147,252,77,12,118,55,76,252,
85,83,12,111,224,207,169,185,58,255,112,253,66,113,196,197,191,86,247,30,204,236,2,50,
252,170,192,102,94,119,178,74,206,2,71,134,159,180,193,85,25,158,175,255,209,62,101,204,
149,40,80,186,142,19,99,205,118,218,78,113,173,140,210,149,100,170,69,186,188,169,82,83,
77,7,1,156,16,159,171,181,183,124,158,5,139,203,229,226,77,15,30,196,10,107,193,182,
193,49,236,58,135,6,241,186,252,168,206,77,4,7,195,23,249,136,96,43,91,212,53,247,
24,98,177,88,93,112,117,94,161,36,223,80,177,186,150,1,197,188,59,182,27,199,199,56,
204,206,91,24,77,21,20,247,167,100,34,83,91,160,144,152,142,77,63,252,243,229,250,183,
242,155,55,23,103,103,215,111,124,227,126,1,109,52,219,56,125,100,12,62,101,80,186,9,
202,141,6,83,238,162,79,242,77,212,102,50,209,233,29,21,115,229,146,249,97,130,172,232,
161,158,64,185,156,255,108,166,87,13,215,218,59,76,85,39,177,123,173,51,83,9,132,6,
230,194,152,76,211,158,180,163,209,73,139,69,210,6,173,89,195,204,104,175,118,93,151,72,
133,75,185,205,60,28,211,40,44,244,35,199,39,131,87,121,55,51,77,79,91,115,98,116,
4,112,52,93,10,171,169,236,220,68,182,7,151,82,187,206,61,36,14,132,198,198,218,51,
113,67,54,65,40,19,71,201,208,56,104,185,26,138,99,134,110,224,117,73,109,16,166,182,
169,99,217,34,51,175,114,243,234,156,193,241,35,16,206,203,93,249,206,98,181,250,216,106,
42,73,156,221,177,94,86,87,227,252,210,18,59,29,56,138,152,155,113,211,170,211,8,165,
41,110,245,130,120,171,205,26,15,127,211,206,237,222,14,30,175,149,223,182,29,167,57,211,
192,46,179,129,193,57,252,130,198,230,69,43,222,136,153,128,35,10,174,197,239,160,154,56,
154,2,193,46,46,253,29,29,146,222,245,45,233,227,167,195,160,181,121,74,202,234,25,247,
212,159,156,223,189,177,254,135,54,129,247,110,61,122,116,90,184,107,91,25,17,241,102,159,
142,159,246,193,237,219,105,248,66,166,54,171,43,107,149,236,176,231,236,219,156,245,200,129,
193,210,19,53,102,178,16,172,207,173,200,118,28,221,72,110,115,127,99,105,131,77,9,116,
65,164,135,153,120,67,124,16,65,183,30,181,84,45,39,128,83,242,134,52,200,53,12,82,
112,54,43,10,249,205,171,49,137,34,158,100,118,118,182,71,90,74,254,32,217,225,158,98,
110,66,188,37,50,166,186,248,242,248,13,136,21,19,96,227,232,222,247,80,76,123,106,19,
67,120,194,14,102,236,66,94,91,210,219,146,75,208,187,159,7,205,76,104,232,202,83,26,
166,26,251,150,149,180,37,63,94,40,221,83,109,99,129,193,28,196,204,223,55,173,246,52,
42,142,236,131,114,110,4,182,73,120,100,148,121,185,161,203,225,234,145,169,64,216,123,17,
147,15,111,174,123,10,58,201,129,159,237,237,74,55,77,175,213,203,245,203,243,253,187,119,
143,117,180,123,242,228,206,157,59,5,215,70,61,147,25,53,192,216,35,165,17,95,23,172,
138,207,15,54,140,195,147,49,65,156,141,240,218,188,50,90,185,114,4,172,73,57,174,173,
97,45,11,244,36,84,185,230,166,37,181,67,33,241,94,46,200,217,114,115,22,148,107,70,
72,129,130,114,173,91,175,103,117,97,6,229,240,221,82,144,186,230,44,162,180,155,177,98,
160,107,80,142,147,227,197,103,8,104,238,117,244,89,65,184,151,111,255,97,253,218,250,169,
180,15,203,95,222,252,164,164,224,12,8,71,160,17,239,11,22,190,176,27,245,135,147,34,
149,220,75,178,215,210,219,8,51,137,188,1,132,243,207,206,205,233,217,30,68,48,23,207,
130,115,10,117,229,196,224,44,180,82,19,175,198,50,249,132,199,36,191,235,75,249,157,228,
91,59,176,46,242,102,20,68,0,41,218,94,106,30,77,232,97,193,107,205,5,226,147,175,
205,19,70,55,159,27,32,177,186,124,251,201,229,250,241,99,109,167,87,75,222,207,17,153,
241,154,210,79,72,221,73,60,45,106,145,51,34,151,114,214,83,11,217,164,48,140,142,155,
217,77,216,156,13,253,176,98,175,80,96,115,185,181,72,115,47,52,191,42,141,113,12,87,
184,35,109,182,133,125,235,66,208,4,83,195,197,100,172,78,185,38,11,74,12,214,253,216,
19,86,167,165,151,142,123,37,182,121,124,214,192,163,18,147,171,97,227,121,196,134,63,66,
62,210,124,2,76,16,130,100,29,177,65,228,189,219,179,118,54,88,96,237,158,189,188,236,
52,147,228,159,191,127,191,68,65,17,146,234,104,71,34,23,55,108,12,42,104,177,128,32,
76,53,227,147,28,110,187,192,90,59,68,193,2,226,86,141,163,169,50,40,186,233,58,90,
170,42,141,82,55,184,160,210,3,51,122,145,145,115,228,88,169,93,107,165,77,78,106,71,
127,101,131,173,137,123,198,203,221,32,205,216,65,33,87,92,106,48,249,77,160,30,84,32,
121,65,152,30,116,34,182,115,52,35,120,40,158,175,151,111,188,80,236,238,119,63,94,174,
58,206,101,108,17,84,156,117,234,73,231,88,106,212,159,97,147,50,37,94,113,46,156,93,
133,156,29,178,119,142,179,155,10,103,103,29,118,35,161,166,249,194,138,106,155,145,244,215,
137,58,99,179,9,162,216,148,33,236,42,114,178,106,14,214,105,58,141,168,123,35,126,81,
142,159,111,72,188,195,73,237,6,118,198,72,145,207,7,148,220,43,79,202,159,62,253,224,
71,183,158,202,51,235,221,31,222,255,248,19,224,63,22,55,63,56,154,207,202,112,229,244,
145,245,120,9,248,99,85,30,86,182,78,129,191,216,40,240,215,120,224,207,76,38,251,169,
204,17,237,73,177,119,81,175,131,231,18,15,10,130,143,151,92,47,30,255,241,100,127,161,
219,150,79,31,124,13,103,243,217,160,178,47,41,10,242,21,80,159,74,241,4,234,203,167,
143,111,156,133,250,116,230,222,234,240,54,66,124,35,217,159,227,100,156,251,177,181,32,95,
49,0,130,251,130,242,114,177,76,231,57,107,249,239,31,221,184,149,73,187,229,242,11,131,
235,33,107,183,41,99,57,148,3,204,171,185,202,24,10,249,169,209,234,185,80,232,52,105,
162,253,158,223,156,127,244,243,116,96,127,59,197,99,59,114,220,85,227,47,75,227,172,171,
78,94,110,153,63,158,32,241,71,104,54,186,26,109,29,174,253,12,137,233,35,174,79,15,
237,246,159,158,93,104,23,237,189,247,46,47,127,5,192,83,2,251,246,11,176,47,15,241,
220,27,38,137,171,182,229,115,208,152,178,77,35,154,69,38,24,117,98,120,231,73,157,193,
187,95,252,231,232,193,82,183,88,101,206,238,234,252,235,24,100,159,177,141,90,246,36,29,
204,244,49,71,87,144,85,213,171,95,238,38,142,238,173,183,78,142,190,179,188,253,190,194,
91,49,163,107,77,44,80,198,68,219,195,203,104,149,134,174,244,32,182,194,140,198,125,119,
125,146,208,184,79,255,242,172,172,97,9,220,115,160,156,219,253,152,247,226,38,119,254,200,
247,104,237,140,227,116,106,83,124,80,114,63,152,105,124,73,172,58,60,84,120,78,160,174,
235,27,192,185,87,127,118,188,207,109,206,162,170,110,46,79,150,39,71,223,63,205,17,30,
124,120,73,186,93,220,240,162,123,108,19,218,180,239,208,38,161,25,210,207,170,186,111,174,
19,10,114,219,213,129,66,252,108,29,252,250,19,155,50,234,161,184,32,109,57,207,215,15,
195,48,218,195,157,29,118,105,210,119,253,237,68,156,156,46,81,157,132,1,205,144,140,28,
115,82,51,19,96,125,93,53,163,224,230,104,176,188,52,5,98,223,86,151,18,95,246,94,
108,71,132,246,165,245,222,157,105,102,190,17,225,155,154,163,254,52,1,83,247,87,160,190,
105,49,67,86,168,169,41,48,111,149,97,222,182,104,103,144,247,185,227,24,4,251,115,184,
170,53,132,13,10,59,189,230,221,134,123,183,81,60,219,43,237,210,53,22,219,90,41,78,
4,180,44,75,173,144,206,34,74,75,4,114,25,109,227,53,173,42,243,110,99,188,173,29,
16,111,11,132,183,29,2,222,182,223,32,183,71,187,35,171,2,111,211,16,98,60,72,203,
55,178,224,46,71,20,231,175,60,151,119,241,60,83,99,103,125,230,208,72,134,148,112,56,
248,223,24,49,140,21,171,224,223,42,207,191,13,135,149,225,223,220,133,130,151,180,216,246,
122,129,178,145,219,78,14,252,208,255,12,143,199,109,93,187,218,103,55,25,251,236,198,31,
183,156,191,238,255,69,19,247,95,0,200,24,236,157,95,143,220,86,25,135,109,107,142,93,
108,76,99,207,206,238,78,152,37,80,33,20,85,92,194,253,182,208,11,122,149,6,17,161,
92,36,227,80,16,236,69,71,27,33,46,187,219,10,33,81,5,41,173,122,149,114,145,162,
36,106,230,59,240,9,248,82,188,255,207,123,142,167,226,11,176,137,147,236,106,178,107,31,
159,177,143,207,251,156,231,247,63,112,55,196,213,134,231,223,130,187,221,116,184,27,122,227,
250,78,54,248,247,65,180,141,95,223,235,118,104,127,218,3,254,58,66,230,228,3,221,78,
92,139,29,6,253,122,26,173,139,68,154,218,238,96,134,9,85,61,74,187,193,228,25,246,
252,231,245,60,237,247,1,124,31,245,219,209,199,154,4,98,39,128,190,157,173,209,38,165,
229,46,36,223,224,203,30,178,163,5,193,92,112,71,221,83,160,167,202,78,2,10,112,69,
81,37,252,155,101,222,226,138,4,68,223,250,213,18,11,232,120,107,245,107,50,97,130,123,
121,222,206,227,129,175,167,107,197,225,126,160,56,28,188,126,45,56,220,173,239,175,98,237,
1,6,230,75,230,225,106,124,250,175,120,165,163,210,113,21,221,106,201,31,197,168,46,89,
5,72,22,53,200,110,130,225,174,22,141,28,22,222,107,102,207,176,2,4,181,212,21,112,
37,27,220,20,143,131,214,162,132,94,101,77,207,93,50,239,87,91,54,197,17,114,182,194,
173,13,149,187,37,52,188,246,64,102,119,9,39,147,39,93,189,136,226,227,97,41,30,46,
68,208,176,84,26,100,14,54,136,167,103,208,72,97,124,24,56,66,188,107,131,27,68,9,
32,29,183,57,1,58,110,131,116,28,16,192,183,212,109,71,150,184,91,39,46,245,216,242,
69,139,157,143,225,93,114,89,160,226,170,102,197,211,55,141,213,44,185,6,217,179,211,78,
182,13,236,76,9,93,190,38,82,15,147,25,41,211,41,80,244,43,244,14,50,226,73,171,
162,111,167,67,59,41,250,113,244,114,15,103,89,165,124,155,35,17,243,173,164,30,191,118,
108,220,245,133,217,62,96,109,194,100,109,141,116,28,154,249,16,239,107,136,193,16,229,35,
152,129,202,138,230,237,169,232,70,38,14,181,113,96,165,149,209,56,120,23,19,26,183,128,
67,93,148,152,32,12,11,17,129,25,107,212,95,39,51,195,64,146,21,86,212,169,120,215,
117,54,6,121,166,35,104,118,132,93,53,123,108,131,61,101,77,133,135,21,150,20,189,94,
108,181,244,190,193,139,125,228,64,119,10,202,49,44,199,40,214,82,2,158,91,234,61,129,
8,57,58,36,170,37,18,32,215,114,34,18,77,172,17,36,135,63,18,255,23,152,251,56,
83,184,231,194,74,193,132,156,110,108,20,69,254,175,235,200,224,70,84,69,2,118,131,187,
137,65,57,202,21,230,129,9,39,69,14,44,20,91,250,58,253,177,72,236,40,215,22,222,
253,230,225,218,183,198,187,238,30,222,209,233,114,60,61,45,101,108,115,236,51,14,83,240,
29,146,84,59,146,106,72,224,20,29,122,191,3,242,199,129,193,206,86,44,149,55,116,241,
1,104,166,220,153,200,232,6,31,197,219,71,137,24,62,94,141,140,205,49,185,27,119,59,
98,114,119,238,236,38,42,68,72,241,172,17,131,68,67,238,130,56,141,206,87,66,13,16,
246,147,228,85,8,50,119,7,160,110,23,88,72,132,195,20,216,207,0,251,27,22,148,63,
75,222,64,104,246,55,241,77,78,142,64,13,211,173,19,46,174,141,232,2,52,239,159,76,
223,246,209,227,209,135,171,230,201,56,58,25,28,231,130,56,147,19,39,199,109,62,53,159,
190,134,125,67,145,35,252,133,186,182,52,34,184,48,249,21,135,178,194,68,42,210,69,104,
2,44,137,175,66,208,109,121,12,43,240,143,235,0,221,194,97,136,55,158,237,159,91,106,
236,127,102,161,32,142,155,146,82,121,147,128,5,176,39,136,3,33,251,69,239,74,85,56,
179,150,114,33,56,148,84,52,170,66,63,141,227,162,110,192,224,95,218,138,133,243,177,41,
254,52,36,142,246,190,19,59,27,145,97,237,74,239,221,79,47,46,94,168,192,247,227,199,
219,109,242,13,16,146,247,201,88,73,170,175,209,158,209,224,148,62,37,202,249,32,134,219,
62,240,216,208,54,9,199,141,108,88,129,190,188,148,116,91,224,168,195,54,145,176,187,53,
116,253,232,53,73,199,89,130,164,13,78,94,58,210,109,186,218,178,244,16,25,68,146,31,
186,153,3,158,14,113,133,245,196,153,71,140,122,107,34,41,194,114,56,244,156,240,167,74,
23,50,186,179,135,138,138,196,164,231,69,115,74,246,73,153,170,82,54,19,254,30,120,91,
28,193,233,124,115,144,135,226,78,223,214,131,69,95,210,218,3,195,188,238,239,95,254,196,
46,78,247,183,219,45,30,29,241,138,26,178,157,80,124,94,112,36,171,223,240,136,228,73,
83,168,29,51,18,97,56,42,82,124,28,211,75,182,181,90,171,190,129,128,47,56,26,120,
195,224,69,106,65,190,208,65,108,106,163,81,107,122,178,108,41,145,99,3,198,19,7,172,
221,219,239,111,27,31,123,185,99,133,99,144,173,10,201,50,50,198,197,177,50,217,245,34,
3,116,84,22,209,71,117,186,20,19,249,7,60,134,160,179,15,90,102,197,169,81,120,117,
173,241,203,144,34,78,243,226,4,195,30,176,82,210,72,122,136,129,218,6,172,81,114,207,
233,233,64,155,3,214,126,19,129,165,221,227,221,59,233,176,20,128,37,28,3,66,15,148,
81,104,21,195,12,170,96,166,145,212,105,214,59,36,205,150,152,249,120,8,231,203,18,65,
23,143,100,76,19,56,179,149,165,92,26,31,236,252,59,198,207,226,148,13,84,208,79,117,
235,77,204,3,37,129,155,127,51,67,222,14,174,44,152,131,11,128,17,32,30,202,20,229,
158,17,189,150,91,164,98,162,128,146,220,203,131,215,120,252,45,93,119,76,150,220,117,236,
186,209,28,230,62,193,207,132,62,75,117,110,189,131,173,18,171,226,32,226,33,205,76,151,
203,241,249,189,251,251,207,12,72,187,187,219,238,126,255,144,98,127,225,88,241,144,3,77,
90,180,62,32,34,9,166,13,238,154,41,91,240,180,89,136,230,49,131,128,50,153,78,99,
221,129,84,88,62,230,151,152,178,72,75,249,176,139,200,144,69,238,78,17,43,101,239,228,
162,170,43,8,238,125,189,127,166,135,250,240,193,118,183,221,14,89,119,139,9,189,22,69,
203,50,192,80,74,116,116,154,195,213,204,40,49,95,243,207,91,166,57,128,106,70,230,206,
89,239,230,223,72,44,97,117,107,97,179,170,243,235,146,132,227,140,47,243,81,37,42,173,
27,213,215,10,21,138,55,84,67,181,143,210,186,237,71,253,60,71,182,165,62,1,77,176,
52,9,71,48,237,90,154,32,22,28,98,150,100,38,22,49,145,52,149,29,137,186,45,24,
227,232,168,169,138,203,112,89,142,116,244,5,69,248,39,75,248,242,177,200,77,22,166,108,
136,89,67,57,178,252,104,45,241,176,100,70,171,37,138,215,33,102,248,139,226,103,219,70,
77,120,62,88,2,94,52,234,165,205,9,239,70,239,93,86,180,76,175,48,247,94,196,39,
144,187,112,235,3,202,57,62,239,147,34,144,16,17,108,29,161,93,43,171,113,72,42,163,
75,56,137,208,23,95,128,162,143,214,9,14,218,54,99,198,218,148,30,165,86,161,89,103,
106,29,142,217,109,45,219,213,9,230,234,218,167,186,72,201,214,249,21,116,234,28,177,60,
227,198,72,131,218,176,178,74,86,199,143,157,187,72,217,141,85,18,119,237,81,255,209,43,
147,195,127,64,212,82,67,228,63,25,114,208,74,111,57,135,116,191,169,230,229,32,29,225,
181,214,29,36,155,152,65,60,54,118,241,226,160,82,208,37,143,223,72,152,101,238,12,140,
162,159,224,113,142,172,254,125,160,32,222,120,133,51,241,116,137,181,35,93,255,30,111,168,
54,3,44,77,40,81,100,90,51,199,212,73,250,132,171,98,37,9,199,241,60,194,29,31,
61,212,161,99,70,158,238,5,40,7,31,56,66,55,10,111,201,75,117,172,172,242,251,31,
94,155,252,120,55,253,133,228,116,17,205,91,38,16,72,219,180,179,48,210,36,95,134,23,
207,137,43,85,67,37,229,1,174,204,112,49,143,32,228,172,13,122,208,184,55,69,7,157,
32,99,248,219,57,226,107,19,205,197,100,108,198,199,36,118,149,70,39,180,209,218,163,160,
119,34,156,166,232,27,198,199,198,142,114,184,185,225,140,208,69,118,134,104,118,73,26,198,
86,51,124,236,249,171,151,207,96,61,161,52,220,131,233,53,16,100,203,108,14,145,244,126,
212,119,181,210,51,19,69,203,237,51,148,178,110,45,209,244,165,145,120,49,127,150,70,182,
9,13,70,21,148,148,6,139,12,84,92,71,150,166,163,150,153,100,166,76,79,1,181,115,
135,79,255,85,12,178,197,197,51,117,164,193,68,165,201,76,149,248,26,241,112,237,129,146,
104,176,38,6,213,106,36,39,61,185,168,104,14,226,60,79,113,45,69,37,84,210,39,95,
124,179,127,253,190,20,5,166,243,119,175,226,234,21,174,59,56,64,70,179,81,27,192,244,
2,152,191,26,220,172,36,236,82,33,219,188,104,200,136,94,165,152,99,85,30,194,195,202,
3,120,88,72,60,116,161,242,104,94,118,59,116,90,253,84,23,86,102,124,131,169,212,100,
133,101,244,94,68,28,44,230,23,74,186,38,179,72,148,132,130,215,38,204,61,13,104,2,
196,107,100,171,143,81,65,97,118,236,238,45,78,91,97,78,176,90,254,78,240,151,0,50,
223,92,124,253,175,125,109,215,130,71,76,67,50,14,70,170,41,142,150,231,85,111,171,4,
215,109,101,69,163,18,120,51,78,150,136,8,152,87,43,198,67,22,53,159,247,27,163,130,
99,223,175,178,204,211,76,174,22,109,95,114,71,20,60,44,28,186,178,84,115,94,77,51,
60,5,122,54,60,204,99,11,132,148,151,130,126,149,140,127,185,91,135,170,101,155,210,198,
57,248,89,55,2,100,128,97,47,71,56,117,136,77,189,86,0,204,154,253,117,245,2,170,
223,88,113,164,102,127,242,100,249,88,237,127,171,150,43,132,109,156,5,240,121,223,118,115,
102,224,11,65,237,118,172,67,200,180,73,178,72,51,28,110,3,11,168,117,13,27,67,246,
154,4,240,106,124,150,221,44,10,174,242,128,87,212,43,101,105,156,82,94,239,125,206,114,
39,60,29,54,108,239,6,224,214,184,208,119,120,210,66,22,170,65,253,5,246,102,132,193,
6,48,75,163,195,142,24,248,145,254,92,125,113,251,203,79,117,72,241,239,237,22,135,1,
88,189,192,102,29,201,97,224,221,57,237,200,123,215,112,246,37,160,61,85,134,123,205,251,
163,12,73,212,11,212,132,224,239,230,225,91,225,12,87,92,15,115,169,175,15,69,78,104,
92,232,124,128,141,3,3,55,54,136,20,250,21,151,173,44,39,144,190,135,165,133,85,187,
98,6,107,37,77,163,201,144,159,126,126,183,80,13,201,159,191,218,77,130,191,141,10,204,
161,15,112,117,8,227,130,203,10,18,79,106,142,244,185,206,85,149,234,245,98,26,94,28,
42,242,8,181,14,114,218,123,197,181,64,157,215,240,207,97,76,11,126,10,34,104,153,119,
173,184,241,234,213,175,110,232,52,236,238,242,114,58,190,154,230,190,180,76,24,154,247,214,
38,253,35,70,200,54,89,178,42,127,221,206,133,32,34,136,89,245,163,234,177,162,27,109,
154,110,159,235,174,77,63,253,222,207,254,57,137,207,204,56,171,16,49,84,197,129,28,221,
208,132,184,72,35,218,246,188,197,77,109,108,89,236,105,113,186,191,171,42,193,226,215,191,
152,126,238,236,112,33,98,153,142,153,114,246,93,247,184,31,252,19,67,250,76,225,92,99,
126,236,37,253,84,248,9,227,168,108,118,243,175,11,147,141,76,211,46,81,126,37,214,98,
15,111,57,134,204,210,95,221,180,71,239,166,180,92,228,41,250,202,244,199,254,248,233,7,
170,16,184,70,166,236,230,244,75,255,152,224,117,159,186,51,209,10,27,105,159,148,144,90,
175,7,199,71,25,87,32,8,142,150,253,110,252,161,250,178,148,176,185,171,105,218,127,60,
229,248,81,146,26,98,39,35,210,45,145,116,230,110,203,34,49,100,212,88,38,150,134,102,
222,58,203,62,12,112,248,209,253,119,255,174,190,174,171,233,187,187,223,61,77,213,217,153,
66,190,117,43,108,100,146,34,5,118,229,86,232,195,93,37,107,180,79,243,42,139,223,62,
251,227,15,149,7,0,67,224,147,92,185,234,215,141,9,252,36,75,194,228,238,226,47,37,
158,222,73,175,147,38,178,18,38,198,34,62,233,75,32,175,218,72,27,233,185,249,236,141,
139,239,168,171,231,189,247,46,19,39,88,147,58,193,154,112,8,16,203,15,35,228,248,84,
237,31,246,252,53,252,0,62,229,112,169,117,134,75,189,85,169,33,233,242,36,161,165,70,
91,253,222,208,130,153,162,156,147,152,77,42,50,11,185,111,47,149,134,205,105,207,42,198,
142,19,45,213,119,135,105,169,126,45,28,146,245,71,15,162,237,47,222,54,208,101,250,7,
188,103,58,166,167,8,178,89,227,205,190,239,184,144,130,106,23,188,100,23,46,146,136,124,
37,46,20,148,71,234,85,35,213,150,90,187,135,208,84,163,63,83,173,36,173,166,161,160,
113,58,45,91,167,74,71,102,17,145,111,197,108,201,71,108,6,27,85,148,53,10,62,69,
127,116,92,10,193,186,39,227,82,32,48,62,59,73,113,41,210,213,141,145,135,234,50,28,
234,128,142,169,216,245,162,253,194,237,44,193,159,54,103,139,35,110,190,205,1,134,202,211,
55,188,211,241,101,255,143,176,44,138,255,2,143,29,220,157,205,111,93,71,25,198,239,57,
220,57,131,206,201,145,185,199,247,195,142,237,90,84,184,249,16,18,66,9,66,93,70,70,
32,88,181,78,27,36,111,72,140,64,200,164,137,110,130,178,76,66,139,16,101,17,165,37,
137,68,80,81,4,193,138,141,4,27,118,72,44,186,201,2,177,232,2,169,149,248,99,152,
247,115,222,153,115,227,134,45,215,157,196,215,174,157,51,51,103,230,204,188,243,188,191,231,
243,213,73,39,143,81,39,17,144,75,213,73,109,84,39,213,139,127,239,73,1,116,209,139,
212,77,225,239,22,202,113,176,46,6,118,141,84,176,240,70,60,78,189,178,179,195,151,106,
4,76,196,101,129,127,234,21,168,3,63,24,5,233,101,113,94,160,55,250,133,220,107,111,
77,227,61,183,179,53,221,222,94,157,129,168,102,117,38,146,160,68,165,180,58,155,100,202,
40,53,12,28,60,220,215,251,119,123,250,181,109,164,244,24,89,145,37,108,33,39,138,36,
69,24,138,245,148,74,84,211,162,135,214,67,96,39,10,84,37,54,155,108,85,201,132,128,
175,44,186,18,114,25,21,246,117,24,77,37,183,127,106,253,69,209,196,111,99,45,200,115,
176,76,54,141,186,9,171,82,195,113,107,141,73,32,232,37,10,226,1,142,110,87,232,129,
87,17,137,191,36,186,63,101,201,162,109,39,131,162,113,125,48,129,7,98,216,173,215,205,
176,172,236,85,87,168,208,154,10,174,136,104,84,103,52,226,169,119,208,167,63,224,43,212,
146,102,108,170,221,34,227,192,124,42,188,247,212,122,122,4,129,169,90,200,200,160,101,69,
73,230,82,152,110,77,241,153,186,138,39,6,35,60,127,9,181,133,210,130,56,42,76,202,
210,7,180,78,143,9,169,24,86,28,119,51,209,17,41,99,43,74,182,212,26,243,157,55,
176,237,163,100,107,186,76,244,31,87,59,13,70,19,185,169,70,249,86,225,98,160,80,163,
48,131,136,248,175,24,28,15,146,154,130,156,107,130,132,43,92,126,248,5,88,130,239,103,
9,66,175,64,97,11,84,29,176,134,109,71,142,83,109,161,176,224,76,136,70,99,20,156,
205,192,186,20,236,87,131,193,167,211,90,68,53,212,149,241,56,154,185,43,128,77,34,118,
214,104,38,250,251,104,122,171,236,232,212,16,3,151,46,37,94,48,184,35,150,212,190,132,
141,107,106,182,5,197,235,197,124,108,202,130,5,114,26,153,156,110,110,118,32,229,10,23,
204,101,53,148,117,123,250,176,49,51,150,177,161,30,133,62,72,209,206,83,69,234,27,107,
0,74,155,77,9,25,182,192,203,82,24,71,186,100,181,241,176,162,208,164,47,171,93,103,
232,17,64,70,58,116,193,14,113,41,122,72,6,69,47,212,7,101,80,144,218,223,54,149,
224,212,224,200,203,57,81,177,145,141,0,45,195,199,235,66,212,131,111,133,22,216,228,178,
14,45,18,52,119,96,27,75,22,173,235,147,149,65,165,181,62,82,80,245,39,159,4,177,
99,136,114,161,182,71,206,94,28,134,102,9,91,39,7,38,92,131,218,219,20,92,140,181,
234,193,12,35,37,2,41,173,38,82,26,36,91,250,245,54,104,243,90,58,124,171,235,68,
22,223,112,152,84,111,134,210,9,205,0,34,251,65,237,83,162,8,12,215,132,68,79,3,
110,38,232,230,0,20,212,162,155,105,248,237,19,81,190,193,31,170,82,10,67,177,81,71,
31,116,165,61,20,185,228,245,183,110,130,15,237,50,234,218,80,227,166,251,111,180,82,246,
174,214,234,73,56,217,217,141,99,89,38,59,64,90,171,55,26,58,165,44,61,60,150,208,
88,60,123,49,243,221,238,64,198,39,139,164,161,17,137,9,40,46,102,187,32,42,201,242,
118,80,138,1,247,50,145,50,136,150,17,171,185,255,39,133,148,157,223,26,115,29,57,80,
70,97,103,103,180,76,82,63,14,130,21,41,18,99,96,13,69,18,53,153,102,71,162,160,
12,164,162,186,35,5,84,84,73,194,178,114,40,194,183,33,23,150,39,97,77,150,84,252,
54,210,196,30,25,171,194,78,176,245,146,169,115,92,253,231,179,57,71,254,48,188,228,25,
135,228,226,14,89,130,161,133,172,128,205,89,85,201,97,32,9,219,225,248,165,240,38,62,
8,112,223,87,17,246,70,220,54,43,81,243,197,78,91,90,74,176,79,169,245,236,168,143,
74,18,99,201,118,25,28,54,53,18,112,176,127,40,21,187,250,199,39,191,143,143,179,41,
62,210,12,207,203,6,121,179,205,10,27,21,70,213,69,84,7,245,78,220,129,191,134,237,
132,129,204,161,21,111,21,41,104,206,106,160,134,209,122,126,4,181,181,186,53,171,57,19,
98,153,88,73,42,61,207,248,12,234,19,70,158,54,214,42,153,234,156,251,189,166,196,123,
121,192,107,154,155,239,25,143,230,245,142,135,116,158,159,80,64,124,36,143,176,138,107,142,
82,182,146,60,53,241,193,128,144,47,2,156,21,54,240,106,0,5,37,185,227,82,99,112,
25,71,213,158,48,102,177,49,98,204,196,74,168,38,81,66,245,100,255,232,80,26,233,203,
167,24,108,250,2,244,158,137,163,74,247,47,124,25,137,128,177,0,198,183,4,151,209,134,
130,133,28,72,226,66,65,183,176,130,16,110,36,137,227,195,201,132,67,88,100,55,75,80,
146,133,50,230,177,110,116,36,163,20,78,47,173,160,98,171,84,112,245,244,232,240,177,144,
207,174,188,251,133,6,110,136,41,28,118,251,126,116,57,9,204,47,110,134,116,56,44,176,
159,20,54,88,52,234,52,28,35,56,49,69,168,31,82,225,96,94,175,201,37,56,204,153,
21,36,235,18,171,148,137,112,24,148,103,49,93,40,193,55,120,97,197,163,224,10,86,140,
154,43,241,189,72,70,59,181,125,109,20,83,63,112,55,51,5,65,82,201,203,63,58,255,
44,45,181,165,231,124,97,52,131,198,134,198,52,5,61,145,89,42,105,243,32,51,5,141,
218,107,34,11,140,11,28,71,0,137,184,148,211,207,130,180,119,13,25,250,74,84,100,20,
57,113,113,84,180,98,167,160,226,80,114,222,157,218,34,143,177,163,75,177,89,246,246,246,
174,114,187,104,65,118,46,125,224,140,66,66,157,129,129,136,25,15,211,34,247,48,45,242,
36,185,92,167,232,205,173,33,247,73,107,53,124,10,145,83,131,182,166,21,199,113,252,110,
195,194,187,112,46,92,71,203,245,30,161,147,158,236,218,66,11,56,123,2,191,12,237,131,
165,195,114,70,31,36,209,209,246,181,251,111,122,108,15,125,37,111,240,149,157,199,151,52,
249,150,232,215,19,41,38,197,34,217,71,145,28,108,176,67,174,235,141,56,95,219,143,220,
46,183,94,240,21,59,67,245,205,254,154,214,190,107,123,223,151,251,153,238,212,76,46,216,
24,84,133,125,111,178,52,59,150,54,80,225,123,238,233,225,254,161,238,119,254,124,113,114,
110,30,111,97,186,141,77,48,67,110,200,180,161,129,139,165,55,24,228,25,152,19,110,102,
198,216,195,222,62,241,206,27,26,174,115,185,237,73,46,237,74,220,116,181,233,83,3,227,
236,97,153,169,203,82,118,140,220,232,162,24,107,120,6,168,200,211,184,103,62,96,120,136,
109,202,9,225,247,70,132,9,159,31,241,174,242,241,163,184,177,124,239,43,151,182,247,114,
84,230,130,145,159,188,186,176,85,179,197,132,50,176,49,151,29,202,148,92,81,102,210,40,
159,28,255,68,255,200,50,90,118,114,252,221,144,227,74,113,134,116,202,205,242,46,73,85,
94,12,64,138,250,87,95,167,83,114,110,189,146,25,168,214,54,177,159,47,94,241,123,144,
132,227,149,97,202,244,210,54,81,49,230,190,226,141,177,173,109,145,169,109,100,123,208,107,
71,178,244,126,28,241,123,239,157,156,246,216,134,161,43,26,42,163,70,103,228,88,210,110,
65,165,68,177,236,74,110,86,98,244,128,52,206,184,167,190,200,243,51,117,62,246,70,172,
226,99,218,191,118,81,1,206,170,57,208,175,136,221,198,29,153,90,7,197,241,37,206,202,
189,241,209,115,162,57,238,229,124,230,231,89,139,53,45,116,91,69,80,58,115,146,109,142,
67,4,240,151,242,44,92,67,130,196,186,226,148,13,137,139,80,105,90,171,31,12,71,178,
19,122,64,92,254,112,31,68,174,188,216,248,232,214,181,107,63,135,158,131,19,161,134,247,
231,186,44,231,137,44,250,15,64,236,49,237,150,174,51,98,55,173,171,6,61,216,7,116,
144,58,171,202,202,101,48,72,176,95,10,72,139,238,195,56,186,188,79,178,219,23,180,117,
237,189,123,137,166,215,221,61,255,186,152,58,143,29,235,216,248,22,151,189,145,185,99,197,
25,116,240,99,13,114,5,151,4,81,27,199,154,188,120,19,209,105,112,24,71,33,140,213,
150,72,196,175,105,15,136,84,141,22,183,189,129,187,54,157,133,63,192,92,16,236,29,159,
241,78,41,36,82,28,72,71,61,127,254,220,253,65,163,99,124,99,64,231,224,168,195,14,
132,149,83,136,208,133,128,52,186,42,116,164,69,194,244,11,162,50,150,42,166,99,87,195,
174,123,145,159,110,250,0,80,173,177,54,53,68,33,41,229,194,236,131,114,235,75,155,26,
32,33,177,100,203,154,13,184,23,179,123,220,226,179,70,159,234,73,123,160,207,190,156,7,
13,7,48,2,227,162,92,20,59,174,225,103,42,182,13,6,2,124,220,13,240,28,0,99,
3,1,185,76,203,30,141,131,250,49,80,112,8,166,215,117,71,188,123,59,120,124,112,40,
113,235,175,254,101,111,186,164,58,181,198,28,217,39,19,242,104,100,228,233,35,178,197,128,
210,97,129,109,79,232,77,47,122,62,17,52,99,24,29,162,92,52,38,201,147,164,150,207,
216,62,16,17,89,53,136,211,194,207,215,131,201,196,13,6,25,73,191,176,34,62,181,236,
205,120,111,133,145,87,22,201,255,210,107,106,85,58,29,211,21,57,87,174,236,81,228,48,
26,72,74,244,12,255,2,192,67,242,74,198,216,204,68,113,103,53,122,62,234,192,86,249,
119,14,184,53,2,75,15,74,38,20,88,178,23,109,16,157,221,167,29,199,17,172,249,116,
170,252,232,213,87,238,73,135,72,49,40,190,218,26,84,50,159,211,197,247,29,28,194,58,
11,238,131,115,126,238,24,54,176,92,158,192,181,133,47,57,249,93,1,130,137,83,167,231,
34,83,231,32,141,249,151,186,14,193,24,152,137,8,168,26,144,244,126,209,25,148,3,102,
70,252,231,93,121,28,44,238,37,94,133,85,38,56,29,113,100,145,73,222,24,170,104,146,
240,117,250,130,206,12,185,46,97,249,65,101,37,2,202,72,117,85,34,152,201,65,98,59,
168,161,108,34,217,50,180,95,16,104,213,29,255,80,248,225,187,44,218,60,8,178,121,57,
135,187,119,239,179,135,189,126,236,98,63,144,172,48,244,149,233,27,199,107,148,9,131,206,
36,191,3,141,89,195,15,195,13,38,3,9,131,227,125,161,124,132,118,89,85,97,164,202,
120,151,216,140,166,82,159,94,168,231,37,251,35,130,181,146,51,152,133,187,56,78,196,117,
60,75,138,183,91,162,11,224,181,201,130,158,107,103,84,112,38,156,253,79,175,160,71,124,
82,16,116,236,112,247,232,209,33,247,211,111,126,117,227,226,251,239,127,247,175,141,165,142,
225,62,11,251,108,22,142,169,66,25,207,164,143,64,127,135,10,57,52,206,245,40,167,133,
126,133,167,92,65,89,12,3,246,19,49,107,192,158,95,243,2,114,109,70,242,203,190,214,
123,104,121,151,75,101,146,208,84,153,9,36,51,1,117,217,191,14,87,89,199,74,203,189,
132,62,249,252,246,93,252,110,141,189,104,105,185,241,116,119,255,205,163,29,201,125,186,250,
238,63,63,254,229,245,237,235,245,77,145,180,203,200,77,195,16,184,200,231,158,8,46,78,
161,36,255,86,104,254,248,105,87,147,78,20,198,15,50,238,112,186,232,194,250,187,227,54,
112,2,166,56,14,167,150,210,164,149,188,232,23,80,190,93,217,99,50,38,122,211,82,8,
66,209,235,181,122,65,251,173,205,162,214,50,193,229,61,211,196,177,183,47,212,10,81,56,
127,254,235,191,254,123,85,25,87,68,204,164,10,75,181,80,90,46,225,181,110,75,108,46,
0,234,133,246,66,172,30,137,74,193,25,151,124,135,104,25,135,70,203,124,35,57,3,88,
21,49,125,198,99,237,227,38,93,79,118,167,127,219,196,40,227,173,104,39,164,5,186,169,
158,151,108,78,39,115,60,57,172,97,9,146,196,89,102,29,76,250,146,149,147,71,187,91,
119,37,24,250,253,157,191,253,251,246,189,27,161,185,146,35,134,49,67,81,100,111,185,0,
178,216,217,210,115,152,77,7,164,75,55,8,253,81,237,19,119,84,159,104,99,163,88,210,
96,246,82,123,225,202,42,121,113,20,141,168,9,90,112,145,13,133,165,53,187,63,126,184,
251,129,84,253,27,223,254,71,120,221,126,237,220,185,195,121,154,164,140,129,15,250,24,81,
188,147,235,89,75,201,211,251,51,120,153,91,100,155,107,205,115,99,183,250,84,157,44,114,
208,12,151,39,78,184,65,206,133,226,91,230,130,61,222,125,176,255,64,100,39,63,188,117,
235,206,157,155,87,158,217,173,37,20,184,94,99,147,59,73,115,249,92,122,248,99,166,222,
242,152,185,65,57,135,54,246,93,89,18,78,143,122,23,231,87,77,215,31,161,104,23,234,
19,170,21,254,11,127,175,169,138,246,204,202,253,203,12,29,252,210,224,230,207,126,119,231,
250,69,56,141,44,65,131,56,241,164,74,204,143,174,4,73,239,242,230,150,75,74,125,93,
93,70,37,28,33,131,77,69,189,193,85,118,141,12,83,215,82,42,225,79,86,62,120,21,
81,39,160,229,156,207,119,222,185,60,159,131,54,50,16,25,61,225,25,107,231,114,220,93,
126,55,184,200,142,236,247,63,110,149,43,219,106,61,76,35,29,90,199,163,175,142,84,156,
29,24,18,199,75,61,189,181,123,225,71,248,217,133,193,224,227,75,254,202,181,103,207,238,
222,152,239,129,67,46,149,85,184,49,106,185,41,251,206,207,121,54,107,12,109,218,239,136,
74,56,92,203,234,40,82,236,78,63,216,173,183,100,255,250,250,235,151,111,62,155,27,183,
230,9,120,246,218,197,24,31,157,155,237,132,55,182,80,222,198,84,35,61,48,23,248,83,
209,192,194,72,108,113,185,15,121,184,92,254,237,126,245,69,177,136,221,185,184,242,205,19,
183,237,134,17,74,141,194,92,76,211,240,179,168,218,54,78,201,11,244,203,209,230,68,210,
145,156,207,104,160,102,125,83,217,193,65,154,214,85,213,51,151,114,226,112,176,229,36,186,
243,173,249,137,19,103,207,222,206,211,175,73,162,91,251,13,234,252,13,25,172,240,76,179,
184,63,17,168,246,30,214,222,123,107,123,107,208,144,116,253,121,50,143,37,59,198,233,74,
119,144,50,39,29,61,138,204,175,179,167,230,249,182,28,47,123,6,146,213,46,148,213,74,
46,97,136,244,253,34,5,176,30,203,128,197,52,212,178,204,23,31,168,112,81,84,109,211,
75,89,231,164,170,220,66,74,236,148,203,232,140,162,38,171,31,222,73,19,178,224,243,32,
200,13,106,98,208,203,6,103,219,134,148,195,67,118,229,26,12,105,237,16,173,124,237,25,
55,30,230,193,43,180,68,200,75,115,69,183,209,89,212,48,57,75,184,76,77,108,76,148,
19,3,229,198,184,95,193,108,214,173,118,41,32,20,95,106,145,10,2,37,174,213,119,222,
190,216,164,110,49,45,187,18,183,236,97,189,145,152,1,231,71,210,246,11,193,115,119,24,
116,194,193,8,120,181,34,159,230,14,69,210,200,144,35,91,54,120,65,216,174,89,141,146,
226,82,79,231,131,142,143,31,112,243,52,4,30,222,136,54,57,32,87,54,192,0,122,220,
130,52,185,27,177,180,27,44,138,71,105,70,2,84,0,68,212,67,6,41,142,192,58,153,
112,137,227,77,128,102,65,105,185,81,55,205,11,156,135,181,175,78,199,224,234,191,130,150,
122,8,191,11,33,103,112,69,129,183,8,101,105,188,153,178,23,207,42,193,147,125,150,199,
120,17,240,243,205,18,58,18,7,147,182,49,11,146,154,196,170,184,165,88,180,151,68,64,
105,28,171,138,168,204,188,39,249,155,178,58,42,203,178,252,127,17,79,255,23,222,28,212,
157,79,111,28,73,25,198,61,45,87,87,182,91,163,104,218,51,30,59,155,217,44,135,37,
217,72,220,34,33,78,120,99,144,208,30,8,108,64,218,248,224,236,248,68,44,50,86,150,
171,137,3,226,0,139,118,137,86,57,108,44,1,33,74,172,120,34,174,172,4,31,33,18,
23,46,124,28,222,255,245,86,205,216,136,35,189,41,39,99,207,120,171,171,186,171,171,234,
253,189,207,243,238,185,144,51,151,223,158,253,30,125,43,62,159,214,250,174,108,44,249,204,
116,40,180,181,148,126,179,84,255,209,155,31,83,32,70,233,105,154,115,53,103,211,222,8,
78,19,58,61,52,116,250,210,240,29,96,167,19,134,31,18,26,61,157,190,83,168,57,78,
222,70,146,117,98,156,244,186,24,37,43,39,189,101,90,102,251,78,109,113,251,254,125,1,
163,9,138,198,95,168,96,180,25,232,26,142,76,219,177,132,242,34,209,75,184,36,148,142,
127,186,134,50,223,56,208,172,108,26,71,98,53,63,186,121,51,241,195,168,249,55,25,21,
185,232,21,177,195,76,92,215,72,58,55,36,80,135,185,149,189,170,230,228,15,18,228,35,
184,54,16,47,75,123,239,168,52,73,106,147,35,50,90,94,35,226,185,69,180,217,99,202,
137,108,94,57,77,100,243,116,6,53,217,224,194,181,51,24,58,209,205,74,54,7,246,89,
169,210,140,23,99,126,53,121,63,161,240,100,20,87,55,202,66,231,199,124,21,53,197,131,
119,255,33,216,148,68,220,7,184,249,92,175,86,116,158,84,48,53,18,4,244,60,221,172,
36,179,230,253,155,209,121,98,50,86,62,160,202,123,144,89,103,76,182,168,68,211,96,14,
210,97,58,63,61,17,29,157,209,19,151,8,65,243,160,46,145,244,40,137,106,70,245,99,
196,176,251,201,89,184,69,12,27,126,136,64,243,160,69,16,157,23,87,65,64,230,62,113,
118,195,177,222,43,10,21,142,69,147,82,245,15,183,146,176,19,44,221,233,12,54,73,254,
112,93,46,187,198,3,191,46,220,196,86,206,240,208,192,29,37,209,217,235,173,120,149,59,
213,54,84,95,90,177,6,214,100,186,186,230,136,16,146,206,53,125,137,205,0,180,144,17,
203,134,222,169,176,245,43,119,70,196,106,243,0,112,121,48,160,50,68,43,103,212,3,5,
202,121,29,213,55,13,50,63,181,96,237,202,108,23,207,228,109,135,49,179,217,86,163,96,
121,150,100,158,249,182,200,69,86,113,176,146,116,43,73,200,210,229,60,177,8,81,133,206,
185,13,197,49,16,86,118,228,11,185,106,147,70,2,132,194,106,12,135,33,44,79,97,43,
42,120,15,1,168,60,185,76,208,246,149,43,8,112,171,244,38,150,137,211,131,219,74,33,
232,149,93,54,60,21,83,38,118,226,66,155,6,212,14,237,177,167,7,107,17,40,232,233,
38,196,60,249,21,39,218,72,233,250,234,225,231,97,131,182,134,81,147,10,242,214,76,185,
178,98,139,76,136,205,14,145,192,208,150,213,182,90,241,224,69,252,26,122,233,10,233,148,
194,129,8,58,112,202,235,67,10,176,183,205,133,116,82,47,117,213,127,186,187,251,87,28,
190,189,167,112,244,139,113,22,189,97,167,180,138,241,87,31,59,229,206,51,249,45,153,45,
167,64,53,205,176,89,197,195,252,11,161,46,65,104,221,158,230,241,82,87,181,60,237,232,
11,165,43,78,207,3,155,71,235,134,4,89,84,179,140,74,223,201,13,111,237,207,159,232,
32,119,120,112,48,115,107,13,213,250,240,32,114,70,192,64,124,177,231,247,44,88,255,135,
133,80,101,183,26,135,232,126,202,50,129,122,194,128,140,73,26,112,42,36,187,137,75,79,
6,114,17,198,29,26,56,37,26,132,84,111,47,1,147,196,105,247,127,164,35,194,253,251,
51,186,251,215,29,242,31,130,225,198,132,61,53,193,157,151,85,154,164,74,8,166,78,14,
150,129,109,88,122,34,31,47,34,69,21,123,163,69,37,201,4,223,128,178,74,153,0,114,
92,52,88,186,16,110,203,196,172,146,178,229,227,211,247,127,162,167,49,187,255,213,244,199,
183,228,12,12,37,141,33,81,197,178,99,212,243,75,168,30,7,147,162,66,197,89,116,152,
116,145,80,217,189,71,132,62,142,228,124,129,64,1,237,77,76,182,114,196,14,235,90,58,
174,10,224,103,87,211,211,159,42,253,124,235,214,213,171,239,253,99,254,111,214,62,20,103,
227,104,245,243,27,91,182,151,226,246,4,154,28,60,99,106,27,233,10,194,64,168,71,32,
209,7,215,112,10,59,3,169,137,242,135,88,95,46,253,254,165,139,73,169,81,15,171,235,
211,249,206,151,58,193,221,157,29,129,22,69,32,237,14,42,226,35,224,44,89,131,87,53,
75,186,119,25,222,211,212,14,199,172,201,10,143,224,91,254,79,106,77,215,18,249,18,139,
226,169,10,5,121,255,101,188,255,165,23,64,124,114,64,101,195,148,76,184,232,116,232,103,
79,79,230,42,113,48,251,106,124,48,204,241,212,97,158,93,5,52,37,37,167,193,208,195,
138,80,85,85,228,210,38,33,50,85,239,201,88,145,104,224,164,168,245,145,11,101,173,114,
156,48,28,41,42,37,136,41,118,25,206,19,96,14,86,225,110,71,79,128,91,28,229,2,
247,32,50,247,176,192,225,128,226,197,193,2,96,220,165,50,68,145,202,141,177,69,121,55,
54,190,161,170,206,119,0,180,144,118,248,227,12,142,27,72,43,249,146,231,246,197,144,180,
191,43,10,207,162,89,109,149,219,213,177,231,149,55,92,77,155,107,75,252,138,99,237,81,
71,67,73,151,192,183,45,11,12,227,63,4,49,69,117,64,82,200,78,1,242,166,150,119,
113,203,180,5,63,154,31,76,221,250,158,31,75,60,28,6,20,42,27,66,164,28,127,248,
210,30,191,71,15,15,15,103,25,81,58,40,97,210,181,198,107,197,195,173,17,253,207,240,
1,157,154,148,199,28,140,125,199,36,165,18,60,0,25,120,197,152,101,160,184,217,150,89,
166,157,97,77,31,101,219,59,27,32,108,150,98,215,166,193,208,75,153,210,62,187,251,186,
36,10,246,138,110,74,130,215,208,102,77,0,72,222,46,3,7,245,22,112,247,128,26,124,
84,154,174,190,2,11,240,123,167,42,166,255,75,56,102,206,249,182,89,107,22,73,89,117,
208,82,56,78,128,102,211,157,116,175,98,83,24,209,150,18,23,145,62,159,130,39,134,64,
102,48,199,66,102,144,206,31,99,21,22,88,61,95,223,12,52,202,36,212,50,70,63,153,
38,138,94,106,95,45,169,249,145,217,119,24,35,193,136,131,220,117,125,109,148,139,132,195,
56,128,207,77,158,186,8,101,14,144,192,254,189,123,47,133,62,253,243,163,233,193,207,97,
56,248,110,150,195,225,72,223,132,154,91,103,68,206,148,197,12,57,145,65,21,144,200,31,
157,150,174,57,135,193,74,111,78,176,254,226,104,42,160,137,31,97,66,210,107,90,66,115,
244,88,131,44,10,53,24,76,26,178,201,243,102,162,103,84,157,88,107,193,250,197,232,200,
72,221,84,110,106,113,89,36,186,177,245,254,128,165,221,58,13,104,9,56,77,10,238,178,
210,196,64,168,58,184,162,161,235,104,164,58,166,115,96,5,238,205,85,14,241,239,127,131,
9,230,204,117,19,117,213,208,197,153,248,145,198,19,31,46,141,24,49,166,134,242,87,92,
40,100,74,99,249,90,122,177,84,41,111,184,84,77,12,11,216,211,226,0,21,138,125,235,
152,197,220,60,125,86,202,121,150,248,118,134,163,82,37,26,153,31,5,167,107,137,61,211,
34,193,216,198,228,168,105,62,221,125,7,157,102,219,173,206,150,24,254,224,111,104,120,55,
193,156,228,107,33,228,232,33,212,176,211,2,198,91,88,248,166,47,127,0,181,33,133,187,
1,247,54,9,45,142,112,204,195,158,30,141,212,131,115,93,30,211,59,114,91,206,143,119,
172,167,63,58,250,100,242,137,163,246,229,126,87,59,8,66,34,7,146,201,16,245,33,148,
233,172,5,39,109,230,135,44,63,132,193,172,30,189,90,123,238,194,48,124,210,51,221,188,
14,11,137,180,143,18,175,168,76,57,207,116,57,123,11,208,91,250,142,233,23,218,18,46,
120,248,206,71,167,61,252,223,44,250,140,23,38,95,139,65,94,205,134,111,188,6,160,237,
217,139,204,169,239,113,206,236,73,248,143,211,11,81,133,174,152,7,204,23,147,207,112,167,
163,38,117,189,190,206,112,244,112,175,217,143,152,68,16,243,3,47,20,245,38,198,137,220,
53,121,48,238,127,243,196,46,140,239,255,115,134,93,111,56,115,203,160,64,134,50,55,209,
207,65,214,176,49,27,247,61,189,68,112,74,130,2,5,22,47,103,175,155,17,139,171,226,
40,79,170,17,252,90,127,8,219,43,242,198,81,178,152,1,6,9,38,135,152,176,21,147,
25,106,50,149,119,166,195,9,175,172,212,190,193,192,4,39,166,189,4,52,183,120,95,208,
113,34,184,72,160,172,144,106,166,206,89,133,86,236,206,131,154,201,43,220,44,222,240,49,
153,69,38,197,53,242,62,135,189,146,154,108,167,193,50,175,214,165,142,61,233,130,191,238,
66,92,170,3,157,153,17,107,226,89,228,210,232,40,161,5,187,218,23,69,163,171,151,167,
199,218,237,7,247,30,76,91,225,9,11,50,58,241,34,37,25,109,38,64,38,142,73,221,
5,125,104,175,215,71,255,195,129,159,5,85,205,53,232,236,209,154,9,231,218,161,233,33,
30,192,80,85,231,234,12,108,108,137,116,81,230,214,224,173,80,11,99,84,147,122,76,232,
143,89,175,115,72,14,230,39,45,60,189,90,28,143,97,216,213,43,16,152,162,30,114,143,
106,107,78,66,130,178,220,246,34,239,188,57,144,204,59,216,119,154,4,109,107,238,214,1,
0,182,116,31,118,13,245,227,200,110,95,60,232,246,221,122,57,63,57,126,250,68,87,20,
135,135,135,211,217,199,119,239,222,117,18,80,182,207,164,27,213,88,92,199,100,125,68,125,
135,95,176,80,119,38,98,26,15,128,67,215,60,148,75,156,103,211,5,187,57,87,52,171,
178,160,163,51,158,42,134,69,207,218,158,247,177,118,247,116,166,175,183,76,85,179,156,2,
200,243,128,201,231,96,233,167,125,175,47,213,245,71,27,64,58,110,208,211,18,191,140,248,
47,59,240,156,221,203,13,156,98,250,215,48,68,217,219,17,146,197,198,242,198,215,240,249,
141,177,255,0,117,207,201,252,197,165,173,125,117,184,189,241,197,191,238,76,95,191,126,253,
39,159,92,132,51,61,239,201,76,248,57,140,221,58,165,193,81,149,59,162,233,196,248,211,
58,131,92,203,43,194,220,137,186,237,8,115,175,201,241,182,3,126,19,110,44,200,158,203,
211,17,197,214,56,86,30,7,76,246,154,94,164,76,146,131,216,231,49,145,180,49,83,108,
47,8,246,90,93,30,5,17,68,123,34,154,172,58,77,243,142,27,46,29,220,60,79,174,
255,101,255,149,197,157,142,190,184,125,128,51,197,81,106,20,154,179,119,220,30,93,227,230,
236,172,43,199,137,21,217,126,232,18,67,233,76,59,51,167,240,130,49,80,218,52,110,241,
150,113,146,189,197,133,92,161,255,80,16,194,217,34,207,92,218,243,160,127,73,169,166,135,
59,67,128,125,105,167,103,205,157,211,147,99,29,40,167,199,191,254,197,193,193,182,3,122,
9,134,68,84,20,27,12,177,81,252,14,190,157,6,43,230,32,71,122,73,224,182,255,168,
11,238,94,205,52,53,29,218,230,53,209,19,236,18,115,142,163,210,237,220,5,201,139,146,
216,77,163,110,93,34,92,222,168,94,69,184,229,212,119,126,245,226,228,119,123,114,238,219,
211,239,188,184,121,120,240,64,249,79,144,251,108,24,106,196,36,0,174,41,95,58,156,196,
136,175,121,101,200,253,164,130,44,186,0,177,51,45,24,46,215,0,38,145,107,9,91,94,
72,188,36,7,229,139,159,244,153,37,128,64,225,114,119,140,91,87,20,157,29,103,50,165,
175,118,78,159,126,207,226,255,31,188,119,116,244,245,15,15,20,20,198,110,150,127,178,157,
180,56,72,243,74,185,51,184,28,239,153,142,157,167,233,231,216,51,13,23,218,138,93,48,
74,13,139,70,169,33,147,141,40,1,215,144,109,226,58,187,81,241,156,237,198,174,72,184,
121,216,92,250,240,203,31,216,157,127,244,173,131,143,166,5,153,58,242,62,245,134,135,59,
73,210,2,186,75,10,86,134,148,197,108,142,237,47,94,174,103,121,9,218,253,201,53,7,
24,79,11,106,131,10,3,114,231,250,163,245,143,181,230,219,219,219,127,152,126,62,207,64,
83,40,209,180,86,188,146,239,34,116,181,108,33,224,44,83,10,242,81,27,152,252,225,92,
34,36,208,113,3,213,145,101,176,84,2,75,159,189,245,232,186,13,175,243,111,227,213,1,
8,233,8,152,189,49,22,18,247,146,210,101,85,92,194,65,123,137,85,157,70,27,50,106,
123,43,33,202,109,21,75,100,116,89,11,187,213,148,170,72,100,66,173,153,35,48,35,166,
221,34,98,122,239,194,163,107,143,197,38,108,235,96,122,251,225,93,196,253,68,44,55,108,
118,97,65,33,37,120,13,174,92,204,52,148,23,138,96,156,197,53,205,38,223,133,245,244,
181,223,60,190,78,148,230,5,24,105,175,222,120,245,245,231,15,133,39,21,187,239,38,102,
60,169,23,154,88,206,147,198,124,86,91,222,119,188,222,136,174,137,85,58,66,203,164,16,
153,85,165,223,233,115,65,161,32,60,242,233,209,238,163,4,146,50,76,122,78,190,174,223,
65,41,246,97,82,197,90,103,230,37,59,184,157,152,153,101,96,233,163,235,59,134,100,237,
29,43,198,138,96,41,50,144,229,172,126,33,243,210,233,205,186,229,82,62,86,157,189,64,
168,163,20,29,176,93,198,70,38,77,91,216,153,95,123,217,133,183,12,133,88,157,246,247,
182,133,174,27,75,153,88,141,85,73,106,225,14,95,216,198,245,74,4,145,47,249,77,131,
254,148,27,123,126,242,158,173,151,246,30,244,247,176,167,38,132,224,50,27,24,236,255,27,
9,122,61,3,187,204,4,96,252,55,146,245,75,52,253,90,191,243,151,63,42,52,69,51,
77,188,45,52,252,217,243,94,37,194,173,15,246,198,148,189,2,170,171,112,181,117,171,44,
205,10,89,70,48,187,233,200,101,89,121,86,184,248,128,125,29,119,126,56,111,188,200,178,
238,200,122,14,54,150,249,27,60,197,112,167,88,167,71,175,164,149,122,95,176,214,178,117,
46,147,142,46,244,35,73,145,113,82,37,40,198,13,134,166,62,133,138,11,114,86,191,63,
126,80,104,38,119,120,106,125,41,116,150,53,12,13,84,240,130,175,187,205,113,215,229,31,
232,60,208,9,253,72,152,175,29,65,56,249,9,124,153,76,198,217,211,26,99,159,85,8,
203,244,105,151,18,165,165,243,119,151,164,130,159,237,156,38,45,209,253,55,111,72,102,119,
179,191,10,127,8,210,92,241,194,86,28,84,205,192,81,60,7,252,117,109,135,180,40,157,
81,39,192,38,194,157,45,201,242,114,139,180,104,112,77,130,182,94,89,118,51,111,6,229,
90,119,222,103,54,31,27,252,205,155,79,167,183,229,51,67,214,0,238,136,217,92,64,88,
207,59,224,188,87,161,150,171,53,255,237,137,82,50,54,39,22,148,137,82,0,65,85,133,
248,85,115,45,83,197,109,165,80,29,28,59,75,152,88,34,105,177,225,73,245,140,205,89,
233,53,254,19,12,200,193,218,30,36,8,39,136,188,194,255,126,1,66,189,56,44,33,212,
199,115,207,34,62,112,23,16,98,198,189,244,122,115,19,167,185,240,91,9,199,197,164,7,
108,125,138,197,92,230,6,175,91,78,16,4,206,99,136,223,193,109,135,1,90,18,3,14,
200,159,217,220,196,182,185,108,23,165,62,223,158,101,149,144,121,0,35,28,105,138,115,142,
233,209,127,59,82,28,178,167,186,215,110,17,231,95,39,146,246,221,185,167,74,85,122,68,
199,125,222,119,76,163,175,106,17,158,247,154,159,247,73,168,222,207,27,254,31,9,91,53,
128,209,227,63,0,145,40,204,157,223,139,93,213,21,199,239,217,157,125,54,238,195,33,220,
123,231,78,102,198,25,173,32,18,210,87,11,125,40,173,84,240,161,125,104,12,90,108,36,
152,1,69,140,49,33,166,197,7,75,51,244,161,162,208,208,7,99,253,65,192,138,73,51,
183,182,244,173,168,47,125,41,84,159,36,24,208,255,166,123,253,218,107,237,125,206,76,38,
213,135,30,61,153,251,99,230,222,243,99,237,223,223,245,249,30,246,179,198,13,211,101,45,
239,142,162,218,205,66,84,187,170,162,218,229,200,55,24,81,237,125,34,170,221,52,162,218,
204,35,38,70,241,86,197,35,30,80,133,179,161,250,35,250,109,63,250,27,107,112,239,43,
52,184,247,179,6,247,62,213,224,138,211,58,51,134,185,133,110,61,234,24,97,210,169,33,
8,103,202,165,158,39,247,16,128,191,204,146,21,96,159,109,222,211,14,138,214,172,225,125,
95,57,182,23,110,50,112,63,11,120,239,69,197,175,8,120,239,93,43,12,51,129,41,76,
156,91,197,191,122,66,77,146,178,203,183,240,35,61,6,158,45,66,26,192,148,176,163,190,
23,24,20,118,160,150,6,237,25,44,78,128,64,215,30,101,58,122,190,118,107,107,204,22,
158,103,65,240,77,149,123,222,188,146,142,154,175,21,237,229,90,46,58,94,59,26,73,4,
20,221,182,145,221,154,144,30,136,2,149,54,82,18,132,7,201,71,16,139,247,52,205,14,
75,5,226,240,142,136,214,244,164,162,58,17,67,216,8,87,23,120,141,215,230,9,11,178,
0,198,151,13,128,69,66,154,138,104,21,214,62,242,181,191,162,250,97,60,139,245,108,184,
26,132,77,139,195,182,148,155,14,98,213,140,98,81,126,176,232,111,89,164,74,50,53,12,
137,0,242,213,72,4,228,41,156,15,56,124,35,240,77,228,183,144,80,194,71,15,28,97,
223,118,21,66,38,161,44,88,114,155,116,170,192,17,214,179,216,203,202,155,201,163,151,191,
206,226,108,86,16,199,144,37,143,228,227,198,152,210,186,126,149,53,187,198,41,78,24,212,
170,232,203,101,250,12,142,172,202,91,212,218,122,88,124,112,160,113,68,157,173,34,133,211,
142,103,238,90,208,212,174,146,163,61,66,117,5,228,156,21,196,82,210,243,26,212,100,66,
250,225,117,132,238,150,250,97,250,73,144,92,239,24,62,105,220,203,72,168,234,74,19,12,
36,109,137,80,147,50,153,88,112,42,93,159,54,160,215,93,143,76,140,116,155,217,47,200,
19,110,22,197,199,89,110,76,75,121,83,148,173,240,236,50,139,84,183,240,163,210,155,232,
26,207,139,239,93,175,158,120,66,212,205,96,243,165,178,185,25,154,124,191,64,147,173,218,
120,157,10,190,55,118,121,140,8,66,210,143,243,132,76,246,124,254,248,68,134,170,234,74,
45,88,221,40,178,29,84,123,144,136,21,218,1,84,228,59,113,149,167,252,164,166,1,26,
97,215,150,118,242,210,109,1,39,121,193,236,138,166,10,62,20,232,180,217,71,69,86,40,
103,96,37,15,171,83,244,186,245,64,183,120,218,116,77,174,75,221,242,245,146,25,202,196,
81,158,99,175,31,68,200,64,22,71,237,181,122,161,187,130,123,36,242,86,29,194,48,127,
140,166,161,123,144,81,59,108,252,8,3,141,158,192,72,97,39,0,165,203,48,97,218,228,
44,9,182,11,103,8,253,55,148,245,78,75,207,146,57,120,139,167,212,5,196,19,118,246,
174,195,153,170,6,251,236,85,105,126,150,191,190,248,210,231,98,198,205,181,14,43,253,189,
76,44,114,45,51,49,4,10,23,138,162,75,171,72,45,11,10,25,186,219,182,84,151,122,
130,238,50,120,183,33,74,114,11,183,15,110,21,156,96,219,85,30,80,21,210,175,77,71,
159,132,134,201,148,32,237,169,185,171,67,250,30,213,97,255,113,153,19,1,94,98,49,220,
52,139,71,8,165,228,65,239,57,247,108,42,232,236,178,207,100,0,147,96,168,89,214,131,
6,235,174,71,62,37,19,209,9,147,247,56,232,58,217,60,222,232,58,229,134,210,190,185,
9,59,139,52,240,38,174,150,254,35,124,254,64,157,106,3,104,214,32,136,231,124,186,178,
59,194,128,199,180,239,202,105,91,113,32,233,40,138,254,71,177,120,46,4,162,108,19,0,
75,60,118,113,221,188,63,231,137,0,251,152,65,69,152,181,35,19,4,250,217,229,231,201,
28,72,241,126,241,253,243,121,254,251,53,227,8,224,68,155,75,254,143,174,134,109,152,181,
2,94,151,141,3,108,110,49,211,138,131,130,134,65,115,153,43,135,247,208,161,52,119,69,
108,80,160,81,77,247,107,211,236,71,146,184,184,223,76,35,42,168,114,142,116,154,9,57,
53,206,228,22,247,9,213,111,92,208,14,79,30,160,138,119,153,66,245,221,229,132,146,33,
46,191,247,37,104,84,167,188,19,105,111,160,195,196,30,77,140,163,167,53,192,0,12,87,
161,139,220,85,111,160,159,25,124,46,129,237,67,188,227,102,39,185,6,42,192,104,200,136,
25,152,88,123,70,39,46,118,234,166,202,180,166,112,235,177,133,37,173,169,243,67,74,112,
97,250,229,156,10,219,199,168,113,194,21,202,125,16,207,153,38,208,36,59,215,144,143,43,
21,108,89,239,247,180,82,71,18,109,38,72,67,75,100,139,50,242,147,185,74,150,61,85,
97,24,14,66,200,53,26,210,94,169,232,166,104,198,53,100,190,131,136,126,42,246,171,89,
60,53,207,203,191,32,115,132,107,162,207,215,214,231,249,57,188,75,23,142,223,195,39,176,
204,34,207,165,104,235,210,114,210,106,205,102,118,181,25,45,95,139,175,135,47,49,79,230,
246,251,233,51,170,223,95,95,95,229,176,62,251,212,146,182,212,179,248,234,202,131,123,255,
164,116,60,219,246,223,221,54,184,185,198,152,42,140,226,230,66,44,56,7,44,190,243,36,
114,241,54,62,15,35,16,172,84,159,133,158,120,214,199,24,43,215,85,61,73,158,9,166,
148,179,92,24,177,238,139,32,95,196,145,137,43,234,227,84,243,153,224,38,157,88,220,175,
62,67,207,231,136,98,160,200,153,6,96,57,3,237,173,170,132,209,107,61,144,139,8,254,
6,155,190,52,45,174,3,33,88,105,69,33,182,208,72,31,233,33,195,186,205,125,10,105,
74,44,226,121,72,139,159,74,156,11,249,57,209,192,211,0,111,221,180,212,41,114,96,40,
167,1,166,129,203,81,159,14,154,34,106,65,154,114,146,28,40,246,118,28,39,108,21,222,
179,66,130,79,214,188,70,220,205,15,103,150,127,105,13,206,193,207,42,21,143,228,116,49,
91,157,137,132,105,86,234,144,171,231,48,220,139,250,26,180,94,73,171,156,219,67,56,181,
57,22,90,160,252,205,231,117,193,89,225,130,179,124,93,11,206,199,59,40,105,195,214,154,
246,253,182,120,248,98,84,44,213,148,120,134,202,154,192,29,108,36,59,74,3,4,195,29,
179,145,119,57,42,48,209,202,102,164,84,21,74,104,179,104,194,206,124,202,86,11,62,155,
220,242,40,11,215,207,99,70,144,2,22,44,125,157,10,128,56,241,204,23,165,200,10,46,
149,35,152,5,216,100,23,111,142,170,53,255,198,214,82,67,250,81,158,109,207,177,150,76,
75,1,68,154,198,53,109,143,41,29,33,18,78,133,9,173,38,143,32,23,38,73,6,155,
114,25,226,100,171,94,202,88,207,2,107,180,62,135,100,198,24,212,208,206,163,91,92,8,
110,160,40,145,27,220,138,167,61,214,12,57,189,103,80,128,12,73,158,74,146,236,195,83,
238,15,234,28,12,225,114,101,153,185,171,173,235,251,254,142,221,145,52,179,178,14,162,40,
236,86,164,189,149,82,181,167,165,234,242,219,38,83,131,197,228,88,186,162,237,15,139,94,
94,123,172,67,52,205,190,45,153,175,104,64,53,180,234,219,217,100,196,41,19,15,77,126,
13,93,5,113,104,230,105,20,174,194,127,171,40,142,146,45,192,160,229,144,93,143,169,116,
121,222,39,70,83,39,147,76,19,67,96,118,38,187,112,96,216,192,61,191,16,45,52,62,
103,148,73,8,246,37,58,222,228,214,149,84,249,48,30,124,212,2,106,41,148,54,128,66,
134,133,196,148,40,79,139,11,156,189,195,121,194,211,34,202,6,79,36,109,88,70,162,236,
64,237,91,173,76,139,178,150,102,95,91,204,119,247,7,181,83,122,184,125,209,243,104,91,
203,33,162,38,91,238,28,205,245,240,133,232,56,209,185,139,86,91,216,253,79,37,203,228,
117,192,85,131,140,180,120,23,91,42,109,137,114,145,254,79,109,28,181,101,55,65,235,191,
212,82,247,242,39,92,194,162,201,27,203,119,116,126,80,227,102,125,92,75,113,143,129,130,
133,194,120,89,134,120,213,80,103,95,229,230,120,249,98,248,177,115,6,227,175,255,123,73,
187,39,137,173,179,148,42,39,71,170,142,91,129,75,83,158,80,105,6,124,129,114,20,171,
50,39,147,251,17,11,203,143,42,249,176,104,81,77,126,156,150,51,237,142,150,169,102,33,
106,210,231,8,162,93,126,116,188,99,15,179,202,37,169,153,244,57,75,168,215,224,148,232,
180,210,25,50,64,131,164,124,207,105,70,5,98,43,144,28,25,143,171,31,27,102,150,25,
18,208,126,243,250,50,177,50,90,155,254,208,221,221,86,178,175,170,220,167,174,120,130,57,
156,84,122,106,255,153,195,22,161,252,115,6,171,70,107,88,146,230,149,120,23,204,222,0,
251,14,185,18,48,81,253,135,91,220,67,52,109,151,207,131,91,74,99,170,224,135,53,251,
177,204,61,40,5,105,92,183,89,16,153,101,222,134,177,82,84,103,70,153,172,152,81,227,
49,204,176,129,185,99,199,109,149,118,208,156,183,98,25,241,76,46,141,114,92,213,111,149,
226,143,37,211,158,74,6,197,219,162,97,67,201,36,224,232,75,213,104,53,70,107,182,65,
248,144,42,95,71,11,24,31,119,155,141,54,48,107,171,85,97,109,199,241,169,124,81,42,
71,149,87,143,161,143,150,11,204,2,145,16,5,143,183,142,11,180,225,247,194,204,107,206,
11,58,48,224,239,166,116,72,138,119,87,186,233,12,158,199,111,178,129,108,116,206,189,57,
24,59,209,84,135,41,21,247,240,10,198,41,105,107,0,12,253,226,163,106,88,33,83,190,
101,227,19,76,4,80,23,79,141,225,99,53,159,144,133,99,67,200,98,240,214,155,116,68,
213,61,222,248,184,253,26,163,17,127,62,89,74,193,53,7,201,221,112,198,73,62,12,202,
161,144,67,172,18,213,52,38,248,143,66,212,163,6,118,65,23,180,249,137,108,46,24,56,
25,177,158,219,48,133,12,227,62,10,159,211,180,203,56,176,146,94,83,237,129,209,146,97,
73,173,175,84,203,12,78,107,164,183,135,138,216,24,172,88,110,212,124,128,213,255,173,80,
46,219,174,40,117,119,191,69,73,90,254,102,17,62,22,242,121,218,64,150,190,215,81,74,
176,166,51,114,229,68,225,250,250,113,246,228,59,117,54,247,184,38,59,167,191,156,178,53,
227,180,28,110,22,86,71,2,167,129,221,182,36,92,76,176,37,225,57,136,56,176,64,117,
154,144,80,185,215,29,72,81,212,145,81,166,167,239,135,67,111,108,118,229,96,193,216,166,
47,153,180,38,147,1,234,237,123,210,242,25,92,112,97,204,99,167,33,152,11,21,71,236,
8,139,252,203,202,158,68,9,203,88,12,40,220,200,40,54,102,35,58,21,23,151,65,61,
18,218,181,240,59,22,26,229,192,46,180,18,217,69,157,35,242,219,76,255,44,196,228,236,
212,139,125,186,150,125,49,41,174,203,218,156,127,37,126,203,81,62,135,193,58,214,236,105,
188,46,121,76,117,88,159,229,197,216,27,90,185,79,118,190,96,221,8,160,164,241,103,14,
112,86,7,72,52,203,12,37,37,134,198,156,67,156,41,176,96,26,75,121,58,222,246,125,
138,209,220,129,86,38,153,135,40,149,184,223,103,32,97,42,115,103,171,117,147,167,60,194,
96,176,161,92,133,125,99,34,123,88,186,162,246,64,116,0,98,163,120,240,208,107,98,50,
77,146,11,115,153,94,106,131,37,45,7,66,103,5,22,207,107,226,105,200,85,109,233,171,
83,214,196,134,148,90,233,236,179,223,149,23,150,187,175,147,238,198,0,232,237,160,79,59,
106,128,134,131,235,86,131,27,190,16,171,240,150,135,54,101,240,23,206,72,82,33,3,7,
144,226,23,181,88,24,178,115,202,221,43,43,227,201,245,100,113,155,235,226,201,23,47,254,
251,214,173,34,147,170,26,180,211,15,201,122,166,157,3,215,246,90,114,234,133,84,199,210,
27,17,88,136,103,133,97,100,216,135,225,133,100,211,58,1,6,215,217,20,182,107,158,97,
114,146,163,55,25,213,67,122,107,191,24,52,155,196,100,16,236,95,114,108,130,27,37,61,
216,228,63,55,98,4,48,204,148,56,104,178,26,197,36,163,169,51,93,167,217,28,45,33,
34,219,34,133,211,15,76,142,198,166,13,124,69,125,144,12,107,233,101,104,149,61,94,5,
234,195,57,4,17,12,253,102,38,152,170,245,64,14,172,228,96,136,163,64,122,118,249,181,
191,127,220,143,119,228,109,180,77,89,84,11,168,200,190,86,35,14,81,63,242,154,246,154,
197,80,28,141,109,176,226,228,216,92,128,98,196,147,225,77,86,5,54,205,156,88,155,106,
217,169,102,247,74,73,200,60,133,172,157,106,134,10,221,194,127,106,200,166,105,36,46,252,
225,39,77,243,35,49,44,51,185,191,230,243,229,96,116,149,156,165,88,101,68,21,35,52,
108,221,153,192,121,168,35,170,67,154,173,142,100,10,8,203,53,251,89,225,173,90,192,244,
54,84,75,104,8,133,113,129,73,186,38,78,36,187,254,6,78,193,145,160,237,196,167,157,
113,177,200,118,129,189,70,9,100,234,130,245,152,236,185,201,204,105,215,84,135,206,37,219,
53,5,69,10,236,25,85,170,161,21,63,164,244,210,2,174,12,172,127,72,234,118,122,105,
1,31,68,2,3,204,14,78,190,60,1,141,93,189,160,67,141,153,21,171,24,61,55,117,
46,183,145,44,231,102,65,78,227,50,73,174,9,22,201,225,57,247,118,172,41,118,38,21,
188,136,172,34,34,51,83,164,49,131,170,198,21,38,189,77,169,76,40,92,173,109,142,33,
119,240,116,174,76,70,55,200,94,192,221,147,167,83,174,189,181,118,38,39,240,16,133,192,
26,201,90,106,142,217,215,246,206,207,203,32,200,139,250,178,145,52,232,204,242,42,140,17,
88,115,250,243,245,7,31,190,178,107,145,48,249,8,45,161,190,202,1,214,40,33,19,244,
1,97,129,114,191,241,224,80,134,16,32,26,98,139,89,175,41,114,165,27,203,21,99,72,
31,5,139,215,9,138,215,76,90,167,54,245,141,254,211,212,53,251,216,83,169,141,13,64,
179,113,251,84,40,230,158,15,126,199,29,50,25,64,143,147,221,177,140,203,18,119,243,187,
18,193,194,74,79,208,198,37,211,176,116,149,144,164,0,153,193,105,81,60,202,253,10,252,
158,220,79,123,95,143,214,119,56,189,240,103,188,151,79,46,223,186,177,220,147,84,144,43,
87,174,125,116,243,153,246,210,109,219,0,16,79,75,156,235,105,135,172,236,5,250,173,161,
155,231,66,170,96,124,61,221,48,135,148,121,181,196,146,226,42,123,237,25,104,188,170,170,
7,251,44,26,123,189,137,38,111,217,204,233,53,5,95,129,238,221,104,111,217,73,90,123,
83,1,0,164,51,33,195,30,111,118,147,227,41,162,67,114,76,237,208,53,53,1,26,240,
191,188,173,35,93,65,95,161,164,219,221,227,87,223,122,119,79,116,180,39,255,116,122,237,
210,201,0,254,127,118,23,75,178,210,145,140,150,4,200,145,140,72,52,164,71,79,191,55,
11,141,16,4,92,110,135,44,101,170,226,78,217,188,111,199,206,125,222,112,18,204,80,157,
141,207,220,176,99,45,73,227,166,19,94,207,162,168,237,133,189,116,109,150,80,116,116,249,
222,103,206,254,59,105,253,85,180,153,39,215,126,252,249,107,69,135,164,207,49,121,116,117,
154,12,168,166,0,120,129,88,204,41,226,11,154,23,33,87,37,200,17,135,201,93,152,40,
225,167,11,188,96,100,225,134,30,112,82,136,65,230,18,76,237,161,222,234,67,88,4,153,
233,249,26,185,226,170,212,196,202,41,194,176,92,212,164,207,41,61,86,135,65,206,10,45,
70,51,152,93,30,164,107,234,44,49,95,172,69,41,147,8,82,86,190,236,179,163,116,161,
79,188,240,206,213,83,31,8,213,253,181,207,63,59,247,179,239,204,158,121,243,218,71,127,
121,181,114,251,130,76,112,186,216,234,246,5,136,130,72,251,81,104,162,155,170,169,203,67,
214,97,109,92,76,147,230,57,191,114,73,46,15,12,138,180,107,175,17,214,214,192,5,111,
60,91,137,186,255,196,94,114,114,252,137,20,178,87,175,93,187,118,236,229,243,198,157,11,
91,170,116,106,91,118,79,167,20,192,57,74,246,177,193,185,27,175,244,139,94,67,217,53,
40,181,136,86,142,56,158,6,237,11,92,129,229,173,250,42,93,52,20,215,103,112,181,10,
123,142,50,203,94,242,40,197,153,235,40,90,82,177,97,193,235,55,222,88,126,40,89,71,
231,95,184,240,146,52,241,50,5,202,28,242,45,181,115,2,107,70,217,103,190,88,168,116,
251,85,238,165,68,211,143,123,149,101,115,167,193,138,147,154,142,133,49,83,179,236,158,231,
11,91,95,251,94,193,235,176,35,62,125,220,25,231,86,245,100,226,172,217,141,235,191,127,
236,41,185,78,39,78,156,57,247,195,199,31,223,57,118,225,55,26,66,16,78,139,48,230,
109,231,134,54,86,149,69,84,24,243,100,51,83,115,122,148,149,136,120,182,75,221,248,83,
239,236,158,205,205,204,87,39,159,126,250,225,135,107,155,231,213,84,154,87,19,60,1,246,
45,50,242,219,176,155,120,139,145,87,215,209,56,156,83,169,60,210,204,179,50,114,13,0,
64,10,184,96,43,124,30,9,87,247,68,189,177,135,11,173,162,69,0,118,65,54,199,186,
119,195,122,203,153,236,219,227,187,199,197,98,114,178,107,18,243,49,57,223,215,130,103,59,
192,178,195,252,59,57,19,87,0,6,19,194,7,186,69,230,176,44,122,25,93,189,254,38,
178,127,85,81,202,36,125,74,148,157,114,98,63,218,108,81,87,235,169,95,124,240,203,165,
248,199,238,92,218,120,227,246,237,219,255,217,221,249,173,49,187,194,75,80,159,207,80,147,
179,143,79,92,24,247,22,180,189,218,225,34,57,37,22,91,178,3,156,64,143,68,5,226,
79,112,222,231,202,11,167,222,190,46,93,198,51,103,206,124,239,229,75,239,189,87,232,164,
211,31,214,8,128,146,131,145,209,116,197,202,191,93,168,149,206,137,214,8,101,188,241,49,
102,239,162,169,225,39,192,246,8,51,239,159,221,124,238,161,204,80,184,120,250,244,173,207,
254,186,251,131,243,104,212,134,102,109,180,107,208,45,66,10,187,38,31,125,58,144,73,83,
160,181,213,74,44,120,133,109,87,23,219,144,70,138,43,172,201,4,137,0,96,172,198,114,
194,210,169,183,178,205,204,39,123,207,62,182,67,199,9,103,5,201,242,221,202,44,85,106,
29,230,166,52,148,216,48,1,212,117,19,83,174,252,70,211,29,221,134,35,73,125,80,143,
97,196,160,6,207,206,100,41,181,63,236,3,130,241,67,105,105,109,62,87,86,116,50,63,
24,130,193,78,182,217,174,207,202,145,64,119,187,33,128,137,223,113,103,114,185,188,234,4,
113,240,250,39,23,31,189,104,254,142,90,52,118,83,135,245,45,168,15,43,8,130,220,230,
228,26,53,235,102,41,225,29,246,97,146,126,59,131,36,252,118,196,214,74,188,207,100,131,
176,75,92,132,4,70,64,202,197,182,156,59,140,117,1,102,99,23,152,224,2,91,235,132,
17,35,83,75,104,174,74,49,13,102,236,69,234,228,34,205,216,60,43,95,168,229,79,159,
92,126,152,135,103,231,254,241,209,167,255,250,126,47,94,49,184,128,194,229,77,61,50,250,
241,43,5,1,209,183,112,149,210,137,247,22,40,48,178,181,228,155,213,111,0,70,96,86,
125,32,19,52,18,42,98,35,110,155,16,195,48,139,229,5,225,213,197,162,215,99,172,9,
101,219,182,12,18,71,26,153,147,143,239,157,253,174,24,142,237,156,254,213,229,180,29,43,
197,234,125,95,158,39,210,92,250,68,77,216,39,26,14,131,110,216,64,190,4,16,19,122,
10,146,192,231,9,123,155,231,198,97,90,116,210,152,246,112,134,229,77,206,46,93,108,160,
28,108,24,99,22,164,112,200,93,214,72,156,65,177,238,182,83,7,14,6,91,114,238,254,
166,154,173,157,123,224,249,231,211,185,215,130,63,250,211,41,32,52,250,237,213,190,183,222,
106,192,129,56,196,214,49,175,31,110,245,214,108,123,80,64,192,101,143,201,21,91,144,60,
147,146,250,225,247,87,86,225,247,55,170,176,224,67,127,194,31,211,140,251,243,103,155,87,
94,49,217,127,88,11,110,167,242,156,220,101,50,150,3,22,0,55,210,58,223,54,236,91,
211,158,143,12,80,22,248,151,249,72,59,64,87,192,203,83,68,90,116,92,170,213,39,173,
71,175,52,66,107,108,221,159,126,108,175,36,28,69,54,109,227,5,90,234,109,44,223,76,
7,26,245,64,211,113,86,196,229,244,185,69,173,51,219,2,135,59,248,46,42,18,112,78,
43,80,12,167,10,35,169,47,74,177,1,130,163,71,4,199,145,41,0,59,0,189,145,140,
118,54,211,14,40,142,116,35,59,48,4,76,3,111,216,91,11,248,133,130,131,158,6,55,
223,88,198,184,91,208,49,138,186,60,141,35,101,245,16,42,30,56,30,168,148,35,247,118,
132,222,193,100,208,32,21,4,132,45,252,89,118,193,235,241,115,90,75,0,129,226,107,9,
32,80,150,109,37,3,71,107,79,183,235,139,242,137,159,81,98,104,54,42,44,13,62,157,
90,223,187,35,214,247,110,117,202,215,62,25,1,178,225,157,154,119,233,53,185,224,51,114,
195,59,163,35,245,214,178,93,144,169,232,8,21,168,151,39,83,148,178,12,42,115,7,220,
180,233,103,180,165,113,30,57,239,229,207,240,210,251,55,235,245,210,137,129,99,105,5,41,
242,144,1,125,236,214,80,68,231,252,32,7,208,234,117,204,138,97,206,133,164,69,94,101,
146,212,125,97,59,87,7,78,37,106,220,208,56,195,246,200,197,87,191,83,109,163,179,32,
45,109,255,239,156,146,255,2,177,40,204,157,223,111,29,71,21,199,239,221,122,118,194,174,
182,198,247,218,215,177,19,67,139,72,213,230,21,16,234,19,145,138,128,7,36,170,164,41,
168,85,81,126,129,26,171,105,228,164,81,158,168,211,170,84,37,144,212,141,68,148,90,69,
68,81,169,98,75,173,84,33,241,163,18,18,47,240,66,243,10,10,127,13,231,231,204,57,
179,235,54,66,60,112,219,137,175,175,175,175,247,199,217,217,153,57,231,251,249,150,156,146,
43,222,229,143,156,0,115,206,76,4,245,3,143,91,3,175,93,207,144,18,110,152,144,107,
177,77,184,13,125,208,235,233,217,92,182,16,204,27,196,188,144,68,29,65,159,62,88,68,
187,162,231,102,235,185,244,75,23,95,121,5,176,34,8,152,88,177,88,145,229,132,21,89,
201,232,140,9,15,179,41,79,137,229,44,156,141,9,152,133,66,119,62,100,168,225,60,117,
148,49,34,41,24,152,32,96,32,34,203,100,27,200,190,114,95,38,136,136,152,224,33,62,
145,0,214,129,164,244,168,46,31,141,53,237,95,171,229,23,219,242,225,223,163,201,6,105,
73,112,240,142,168,3,120,211,24,144,26,9,107,130,219,230,112,27,8,13,217,215,135,134,
88,92,136,32,67,8,104,210,68,182,161,23,179,183,90,253,197,104,41,174,225,212,122,35,
236,49,90,191,194,234,30,252,7,166,114,210,144,21,210,89,47,175,90,24,33,168,247,71,
202,6,54,204,177,97,218,173,101,131,234,5,14,165,89,50,232,155,90,243,192,89,246,131,
130,94,75,17,40,163,227,103,254,26,117,76,205,38,86,232,87,128,22,92,35,181,228,195,
222,202,48,66,8,114,111,236,171,42,113,17,235,2,66,24,80,165,4,63,192,109,7,59,
190,49,232,140,240,224,167,77,198,182,8,242,101,52,185,7,214,4,182,149,145,206,59,182,
51,201,228,228,241,227,217,160,241,192,18,99,99,26,78,26,55,148,60,166,2,3,102,103,
16,154,218,44,49,74,78,183,38,33,5,85,138,96,67,25,11,22,62,98,79,136,38,123,
45,240,74,24,127,65,86,46,29,109,30,32,50,42,218,94,64,154,200,148,20,57,25,136,
51,129,101,206,131,11,169,225,14,8,198,100,109,105,118,16,124,234,18,202,196,48,64,78,
50,243,6,33,32,240,21,222,140,37,24,88,63,68,13,123,181,202,102,154,60,196,68,228,
48,181,165,128,104,205,23,213,154,208,60,15,118,4,125,24,48,23,216,162,85,20,250,58,
112,121,13,134,27,0,90,232,117,173,22,38,54,75,200,165,51,184,96,71,22,124,82,84,
6,167,99,9,141,142,116,214,168,28,109,4,95,64,105,139,135,128,64,84,29,41,32,32,
183,225,159,243,124,205,122,10,8,182,68,1,161,157,135,3,65,13,187,132,188,86,60,214,
154,110,85,71,36,227,172,84,205,143,228,121,117,235,97,141,25,236,60,180,177,88,215,249,
202,14,164,53,115,217,55,49,49,88,129,93,195,88,109,190,101,209,53,60,161,42,233,26,
89,24,136,146,152,39,70,47,87,58,160,207,90,107,198,144,60,160,132,228,41,28,126,103,
83,50,53,124,140,89,121,148,204,55,164,229,76,223,177,150,179,120,251,244,46,142,102,49,
132,214,215,223,111,240,57,244,56,207,92,56,109,201,78,106,206,42,135,122,109,245,75,43,
212,29,127,25,173,224,151,247,207,160,243,158,237,233,193,52,149,60,188,169,101,198,163,154,
190,23,91,32,139,84,96,5,178,253,4,188,28,81,123,28,164,126,156,210,233,236,207,148,
48,196,85,212,82,51,241,75,104,242,130,133,12,110,180,202,165,35,232,14,81,91,90,1,
182,40,213,67,31,173,42,63,240,84,49,163,212,99,75,224,216,19,217,163,243,216,18,57,
176,147,124,132,185,34,203,60,253,159,60,80,133,44,165,230,40,194,152,61,66,21,181,48,
230,218,62,188,181,142,210,11,56,141,255,120,230,153,103,22,97,105,28,141,8,164,77,157,
133,19,19,185,146,230,199,11,151,246,100,20,124,14,195,193,175,30,227,95,177,175,105,112,
48,217,170,144,146,247,171,123,200,164,75,84,53,124,91,15,216,1,99,27,209,87,93,22,
29,7,71,191,175,137,226,78,66,2,238,107,132,234,82,41,209,37,209,77,224,245,121,232,
151,17,77,3,23,168,201,207,120,170,75,86,117,66,29,9,24,51,66,239,55,37,196,139,
63,239,230,114,163,82,188,78,191,39,209,182,92,142,152,48,84,183,9,142,9,107,75,178,
167,244,45,153,81,125,142,180,212,137,172,98,95,117,186,95,106,182,73,170,192,149,216,235,
104,108,180,245,44,10,225,32,110,182,63,254,120,105,227,237,183,125,168,176,194,185,113,107,
104,158,239,91,142,223,227,158,181,200,15,20,78,41,5,23,179,109,69,180,254,97,49,153,
120,138,251,88,136,78,31,173,212,2,89,109,13,36,238,206,242,147,10,187,141,96,188,113,
18,98,113,228,242,242,146,68,237,137,215,5,191,134,36,29,46,11,18,56,16,3,130,128,
178,39,186,177,180,252,85,118,213,137,5,132,21,71,8,234,239,139,69,59,95,107,79,90,
81,72,45,147,206,185,243,16,128,7,122,52,54,140,30,132,151,98,150,170,179,246,11,67,
8,187,31,212,125,121,205,23,244,59,219,135,193,200,244,202,85,20,127,65,40,125,114,172,
40,11,109,98,97,153,249,249,220,12,183,98,27,60,44,134,128,147,33,238,93,247,156,185,
187,166,244,84,49,26,193,218,164,101,189,84,16,39,153,166,119,206,197,180,135,96,47,37,
11,72,162,205,186,87,18,143,40,131,250,179,167,172,45,206,18,21,116,134,195,112,95,151,
146,5,108,234,37,94,18,72,110,26,17,187,169,18,247,103,145,53,99,155,195,127,49,242,
160,205,83,155,95,69,198,203,194,156,220,180,230,92,119,198,9,12,199,250,89,42,58,51,
216,130,153,112,45,84,214,105,169,56,123,41,242,63,231,209,169,231,97,170,254,84,33,127,
50,242,106,115,164,62,80,168,54,125,147,31,99,17,55,160,94,212,14,112,106,141,191,240,
43,28,194,43,171,80,177,122,228,208,238,175,183,239,138,10,127,243,183,155,215,95,61,122,
244,232,21,211,31,198,105,33,183,111,146,50,107,96,57,163,159,122,147,188,66,90,94,241,
110,8,230,153,173,65,194,14,157,22,189,136,93,17,156,137,97,12,193,72,101,157,195,162,
61,76,83,115,93,135,153,222,142,35,211,173,66,176,234,248,232,40,238,61,70,19,202,185,
198,35,138,68,173,115,28,51,129,74,92,98,169,79,156,55,68,184,133,182,23,129,182,212,
3,243,69,76,156,82,34,139,127,44,53,26,153,216,143,224,70,78,229,74,165,227,49,172,
9,158,164,152,140,101,112,26,19,193,16,5,56,147,232,79,109,146,148,116,222,139,78,187,
116,171,54,233,62,91,90,85,106,159,45,249,125,96,155,167,170,34,156,145,138,176,208,213,
62,138,10,19,69,22,193,136,239,147,79,254,117,236,152,39,12,165,192,11,189,238,209,22,
9,85,69,168,245,74,67,247,18,56,113,232,225,4,151,187,46,172,0,203,35,142,236,76,
103,0,68,30,143,208,200,49,111,140,50,181,177,132,119,12,74,248,152,169,154,85,216,113,
97,213,76,103,153,47,70,144,75,181,106,206,240,148,66,247,23,74,115,128,74,25,248,68,
34,98,163,230,72,23,24,61,112,8,16,17,68,138,183,131,26,247,83,109,128,71,56,231,
32,218,33,77,241,168,219,29,215,16,220,29,80,136,168,139,205,54,229,217,0,119,193,32,
215,228,155,148,67,78,8,34,224,176,194,27,42,244,181,167,24,119,112,26,246,236,48,229,
133,242,191,94,162,226,133,229,199,124,214,60,187,137,89,48,134,58,95,90,63,137,60,199,
175,219,198,87,57,144,212,36,231,116,155,246,191,17,140,151,98,53,47,61,206,92,146,50,
248,121,170,58,83,9,237,126,238,150,71,59,239,223,218,61,252,35,162,163,124,176,13,137,
163,99,47,125,109,243,216,137,163,71,95,217,183,79,40,129,26,18,141,149,199,54,110,140,
26,108,30,219,202,255,170,162,2,110,15,130,73,246,51,205,200,133,108,225,137,79,152,97,
146,89,4,134,99,144,78,138,254,117,217,38,207,10,162,126,20,63,63,179,130,188,89,11,
135,183,158,242,222,16,38,195,19,154,96,197,225,198,224,86,232,121,233,71,149,174,93,145,
72,180,211,78,110,33,117,118,153,12,103,65,129,169,22,164,15,18,108,145,249,19,22,152,
255,83,59,59,148,90,249,179,35,41,210,10,188,210,98,201,41,49,139,195,27,17,8,201,
83,226,209,70,95,187,220,149,114,129,158,139,104,39,138,41,105,67,176,180,236,223,158,70,
15,125,140,78,130,128,204,112,26,197,13,199,195,112,142,126,114,243,234,238,213,155,31,236,
144,170,21,194,243,229,247,206,157,59,123,244,232,229,59,155,111,190,153,216,150,218,3,88,
11,107,120,216,49,132,216,84,135,98,244,91,69,17,33,89,180,186,214,40,84,190,218,54,
12,212,44,39,230,171,148,72,134,84,86,78,206,78,141,90,56,210,74,88,118,220,213,30,
195,179,184,76,79,68,159,103,177,206,92,1,236,239,25,61,43,89,55,69,141,165,245,114,
244,247,205,136,240,235,32,228,156,168,106,207,104,201,79,41,86,89,99,153,195,50,23,178,
231,92,124,235,230,101,248,42,198,36,178,108,107,92,34,160,250,87,59,191,77,217,167,140,
41,225,27,12,73,73,40,38,235,68,59,182,178,38,179,148,215,186,114,17,247,38,25,2,
235,255,137,86,208,139,79,91,62,212,51,95,117,40,176,129,65,175,118,171,20,179,211,66,
172,133,201,186,51,187,235,16,187,239,194,216,119,103,247,44,196,239,185,115,47,253,234,189,
115,167,254,116,253,211,79,239,221,187,215,117,38,122,153,25,215,152,54,181,131,222,198,216,
217,164,212,154,157,75,22,158,162,210,37,87,118,110,88,244,216,6,6,170,137,189,177,243,
177,29,211,77,59,232,26,247,56,229,11,197,200,52,113,53,131,53,39,144,236,105,146,19,
102,237,171,151,76,24,211,81,123,97,122,61,118,190,92,26,111,134,219,196,210,70,219,119,
203,177,32,196,20,39,207,18,108,106,75,176,49,189,94,215,14,25,39,119,73,91,215,134,
84,33,174,163,135,216,56,58,81,42,247,138,166,32,178,73,62,107,109,90,17,109,109,96,
239,197,227,104,134,116,216,22,235,99,6,130,61,178,157,149,29,146,195,45,1,69,103,46,
106,87,25,157,252,187,85,136,217,59,16,185,207,141,209,242,240,250,243,155,175,222,191,113,
227,254,253,251,30,147,213,170,206,58,21,159,218,142,200,198,175,138,198,98,112,110,244,42,
102,106,252,253,192,185,146,151,11,168,65,98,186,138,206,249,130,99,184,44,78,31,11,87,
70,227,55,141,84,36,147,20,10,182,140,229,124,84,33,195,1,114,168,123,30,76,31,151,
145,71,9,110,214,108,233,49,102,177,203,237,41,121,205,71,199,138,241,5,179,166,112,86,
52,69,133,236,211,240,51,180,242,67,237,175,170,33,29,174,24,62,215,201,172,173,87,86,
110,22,109,113,34,87,160,95,154,182,28,193,246,56,170,159,69,59,98,29,53,107,95,133,
3,90,176,93,26,206,117,94,157,189,143,247,255,237,59,199,145,198,190,185,121,226,187,151,
33,24,239,167,164,142,28,9,45,127,230,242,191,110,97,106,151,37,148,55,150,162,113,32,
186,204,140,188,120,189,9,3,11,175,185,252,155,127,85,213,137,161,55,253,227,128,114,20,
128,4,79,47,217,20,118,85,174,177,192,47,51,190,111,98,179,199,221,42,175,162,198,70,
107,151,185,127,110,236,7,235,51,202,90,107,129,93,59,112,250,235,218,223,130,45,167,66,
49,22,197,239,53,146,18,10,138,100,145,189,146,82,112,234,3,43,213,71,107,171,178,101,
53,137,249,25,91,36,212,1,57,47,205,0,178,198,247,239,241,179,144,42,179,60,255,159,
210,20,232,9,169,88,216,127,102,103,253,59,187,187,47,162,110,230,223,87,126,112,226,199,
223,216,56,241,209,71,31,233,44,115,216,129,124,81,136,66,57,187,162,27,55,77,208,200,
124,71,99,178,104,79,246,145,149,50,217,8,218,21,135,154,186,97,206,196,25,21,142,246,
86,170,65,111,210,122,89,26,16,52,217,104,210,119,101,185,235,11,30,244,197,127,60,114,
151,193,97,193,78,227,77,221,58,175,248,218,246,26,41,118,88,148,17,235,178,184,53,6,
103,134,105,199,32,229,229,214,152,69,106,25,22,98,201,5,34,126,226,0,80,106,130,42,
100,114,73,166,155,153,65,88,31,102,35,128,67,239,188,78,139,58,207,82,58,255,244,203,
39,55,63,252,240,67,189,207,46,164,251,173,49,63,110,91,3,16,97,136,136,130,64,243,
192,44,244,110,108,30,146,230,197,20,149,193,220,56,81,163,85,85,25,241,105,207,67,60,
185,202,185,108,80,10,162,38,31,72,193,5,22,42,36,95,222,207,64,15,167,176,129,233,
159,1,39,25,35,249,190,68,173,16,139,84,222,222,205,74,111,50,227,172,4,122,184,178,
230,106,88,122,97,214,214,212,220,183,218,139,38,36,68,91,179,70,173,139,210,50,60,167,
211,150,84,180,172,151,125,127,247,236,107,175,79,238,238,172,147,98,110,115,227,212,249,11,
47,62,121,249,242,101,165,111,168,93,57,82,248,185,177,66,214,2,145,28,149,67,41,28,
78,69,19,147,49,108,200,6,206,86,54,231,128,201,196,160,119,82,218,60,255,19,39,122,
67,221,224,165,146,108,4,22,146,0,205,46,124,199,226,236,177,82,57,212,222,225,88,137,
24,181,34,88,160,20,35,84,109,198,112,244,61,234,243,122,139,151,203,24,209,150,246,131,
178,168,50,165,36,151,220,254,167,50,246,228,90,187,167,119,182,119,191,0,23,42,87,57,
93,222,56,249,207,27,91,91,108,18,149,17,86,114,232,165,211,5,36,1,14,162,100,105,
13,210,190,109,195,145,16,48,154,217,73,133,55,25,251,79,200,47,129,253,26,216,38,141,
179,110,185,196,234,140,13,85,215,128,41,18,185,167,26,18,146,39,136,4,251,224,236,205,
255,177,46,41,165,19,117,229,114,237,227,210,234,64,196,229,193,66,39,106,209,238,153,209,
159,130,39,236,178,114,94,128,142,177,234,173,201,169,241,65,84,172,155,222,74,39,74,204,
91,130,187,229,146,100,115,30,151,50,191,27,212,167,242,81,188,118,173,160,26,8,88,34,
23,118,228,66,60,161,3,24,35,172,37,46,116,65,140,72,51,19,142,0,221,212,97,43,
65,18,128,160,136,56,129,83,91,113,117,32,101,151,245,140,195,107,88,86,55,110,225,148,
214,70,141,62,214,11,196,130,35,172,254,55,67,35,104,93,34,33,152,50,211,178,0,178,
142,77,23,157,112,1,249,204,15,65,153,173,104,54,147,36,28,95,36,51,160,10,64,133,
169,126,26,103,144,68,91,128,36,236,208,63,80,131,155,37,228,177,99,229,205,70,249,204,
83,106,31,4,229,116,213,36,34,16,2,58,176,194,115,9,24,12,112,11,101,150,17,20,
82,58,144,132,58,166,190,241,216,173,71,119,196,40,238,213,157,115,27,247,79,50,228,97,
218,40,250,131,48,33,60,220,65,45,118,51,35,244,199,20,153,2,104,131,138,38,107,200,
25,160,17,145,28,81,178,49,211,107,210,98,96,228,144,141,43,127,42,43,155,73,233,173,
48,12,227,178,116,181,161,178,190,205,36,48,130,96,3,129,63,248,148,3,108,1,116,253,
120,135,197,173,3,24,3,29,1,102,48,216,131,177,52,112,100,110,239,222,190,185,123,120,
156,172,194,79,98,136,91,28,70,195,196,148,244,154,14,102,205,207,105,126,48,37,12,195,
210,52,152,61,131,208,183,0,238,209,216,195,22,134,84,185,161,232,63,172,242,209,164,168,
108,128,164,87,162,84,120,143,171,177,185,108,12,22,163,202,0,149,220,77,186,109,8,166,
218,157,71,249,92,123,123,228,240,211,119,214,15,105,29,238,83,27,231,95,222,124,131,200,
191,102,161,217,99,68,150,151,237,81,35,230,12,76,153,150,2,11,251,217,163,101,64,119,
236,112,17,78,233,233,87,116,141,60,180,26,230,116,86,229,40,200,17,14,64,124,207,39,
253,233,213,111,159,186,219,104,97,246,230,91,111,253,229,250,215,95,249,141,117,138,151,175,
8,52,192,139,37,46,137,16,221,43,11,204,102,228,33,145,25,59,36,172,195,208,184,76,
249,25,195,99,36,56,13,114,228,31,191,245,243,103,191,162,2,231,243,155,23,223,254,195,
198,50,105,231,73,231,194,6,134,176,149,21,106,156,113,43,151,39,30,127,147,110,94,158,
179,232,15,186,25,153,121,163,114,163,230,78,2,97,39,255,47,109,216,169,187,147,114,252,
23,183,119,182,83,177,249,247,224,66,3,254,223,162,109,40,102,182,45,173,207,231,133,121,
207,120,26,143,199,197,173,50,24,156,95,31,235,106,108,209,67,158,45,37,225,99,137,11,
140,94,12,156,132,108,133,52,181,83,95,67,64,57,28,0,157,23,53,208,6,29,16,150,
203,221,67,219,235,183,117,191,175,159,219,184,102,181,251,220,161,145,220,49,201,219,242,49,
8,212,170,202,87,87,39,86,202,176,195,135,223,207,98,124,103,148,29,118,180,87,59,219,
109,131,90,33,115,122,76,11,215,250,44,132,218,77,39,91,123,119,83,250,80,210,229,19,
208,17,143,199,50,52,208,130,195,211,3,106,18,127,230,23,11,103,245,184,28,186,118,109,
99,227,155,55,78,193,254,6,218,239,72,45,148,36,130,62,89,222,151,215,245,88,113,133,
53,183,28,227,137,234,83,113,123,86,176,29,224,38,177,250,196,241,173,199,182,116,219,94,
120,225,194,123,199,175,159,218,73,28,30,153,90,224,246,193,237,24,60,180,97,180,19,250,
21,2,193,204,210,131,49,179,143,60,169,14,73,63,36,66,33,149,208,183,41,121,8,162,
193,5,84,146,67,67,213,148,168,232,105,91,65,17,37,219,250,220,87,111,31,82,41,253,
23,127,120,236,250,133,151,79,127,63,113,8,69,209,173,240,0,85,154,55,82,70,160,45,
39,37,10,230,129,173,154,40,52,229,134,147,87,251,211,239,198,146,185,180,165,203,202,242,
137,232,148,85,9,38,187,178,254,220,217,91,59,88,65,51,58,82,141,218,141,215,46,94,
188,128,10,72,231,185,69,59,211,32,36,128,91,83,237,233,208,225,242,217,61,147,122,91,
65,23,162,223,255,193,10,186,200,212,204,162,127,171,115,110,75,75,161,213,79,56,21,51,
176,140,30,245,130,100,100,206,43,109,81,78,63,138,231,196,180,151,31,143,200,136,237,131,
213,179,44,183,7,189,244,169,11,91,91,127,60,125,122,193,86,73,228,243,10,135,19,252,
212,81,13,93,179,195,135,74,141,112,111,97,68,29,161,70,3,153,59,19,187,239,56,44,
183,248,94,15,190,246,12,140,180,20,17,139,4,69,116,21,21,153,211,46,171,215,61,44,
140,95,159,110,229,140,138,10,154,244,238,78,75,41,147,203,221,237,155,55,103,36,80,131,
62,245,232,243,167,223,128,192,56,243,183,191,27,44,6,92,201,237,28,127,237,230,134,69,
206,160,9,159,131,186,148,186,3,81,58,171,255,59,11,214,64,29,226,50,106,190,233,42,
33,93,98,144,218,27,236,148,214,150,27,75,253,48,24,16,27,44,73,38,239,64,33,3,
134,77,209,119,188,230,144,24,184,104,87,216,73,214,34,180,95,160,43,136,66,70,27,235,
61,40,144,214,210,43,99,150,76,221,220,221,253,233,234,168,226,17,206,230,189,123,23,158,
124,242,213,21,22,93,175,160,140,30,98,103,78,132,226,73,62,12,223,76,106,83,23,78,
2,220,7,123,176,128,188,227,88,183,34,207,66,246,233,116,179,44,185,7,97,42,244,77,
164,190,54,253,80,227,147,164,61,35,145,1,73,190,69,145,13,226,182,162,88,170,133,94,
128,58,220,68,87,216,71,48,215,128,4,221,43,14,59,209,90,48,10,156,160,171,36,203,
89,95,218,217,185,147,86,44,158,250,214,59,239,108,222,185,120,220,33,15,146,161,134,201,
141,167,60,72,66,32,224,159,89,148,134,167,107,142,114,38,240,86,52,58,19,81,119,199,
247,51,144,110,183,228,128,6,63,163,147,81,92,14,221,196,202,192,39,34,126,159,131,179,
209,138,248,125,101,121,226,206,13,30,126,120,45,168,0,218,220,8,226,36,6,187,96,90,
229,34,77,139,64,176,99,166,218,73,10,250,76,18,26,154,227,8,61,9,230,43,70,71,
132,43,187,103,179,0,250,210,165,139,23,93,165,36,81,1,128,2,112,16,212,224,139,208,
22,230,59,47,121,239,14,130,226,125,5,193,6,19,132,106,172,165,126,66,228,240,115,147,
158,146,27,174,121,250,76,13,82,9,54,10,84,134,106,84,197,5,109,233,106,5,97,173,
46,87,89,64,255,63,33,53,187,202,163,105,140,127,27,18,183,59,179,68,1,152,187,124,
249,212,165,75,155,109,174,151,160,118,16,118,239,32,10,234,147,232,26,4,239,7,13,20,
1,165,240,176,83,48,96,153,99,45,125,183,6,123,184,54,7,59,142,231,26,215,218,144,
10,53,129,131,187,82,51,209,0,21,142,128,19,89,27,119,44,234,198,24,91,65,225,62,
4,89,190,14,38,6,214,0,155,250,98,86,185,254,30,30,11,11,190,236,9,229,239,166,
173,81,209,53,125,16,111,109,87,28,114,216,150,17,106,249,169,225,102,195,30,206,65,212,
207,193,187,231,15,202,223,61,114,156,110,4,132,64,193,49,245,47,255,172,180,129,46,211,
6,58,254,0,109,248,203,32,188,79,45,245,153,96,19,216,37,58,128,126,176,204,5,127,
118,233,146,178,157,19,29,160,101,37,255,162,168,249,241,179,86,177,137,154,159,215,20,154,
71,178,154,26,14,112,82,227,215,78,141,95,139,160,92,149,244,120,92,244,123,85,227,227,
123,10,117,253,100,126,145,212,241,243,170,142,231,161,31,36,89,71,153,108,176,113,190,103,
18,243,25,242,120,59,211,171,6,228,241,42,119,15,108,248,146,228,239,181,151,191,103,208,
184,145,199,107,169,138,206,25,244,138,105,185,8,35,87,208,210,133,83,13,229,48,232,163,
100,185,230,221,195,233,196,131,66,251,188,129,142,133,152,71,120,118,232,29,82,138,49,213,
1,219,45,43,50,34,213,80,150,196,146,182,61,119,138,199,106,251,157,220,251,252,30,70,
187,41,185,241,255,34,140,199,71,145,4,110,239,246,181,243,35,55,196,79,245,47,253,187,
164,254,183,248,112,187,111,242,240,190,135,224,203,67,240,229,161,255,0,200,36,204,157,207,
111,92,213,21,199,231,93,249,206,13,247,105,148,206,76,198,246,184,78,17,136,160,224,118,
213,5,85,119,20,200,134,21,49,63,235,69,203,216,45,2,183,170,53,134,46,137,77,90,
218,202,128,9,17,32,197,17,200,141,98,203,25,181,42,43,216,33,117,219,170,155,178,168,
170,246,143,233,249,113,127,156,115,223,155,176,173,149,235,120,226,137,253,126,220,119,239,185,
231,158,207,247,219,118,44,191,109,249,183,183,160,222,29,252,193,67,131,175,77,203,155,50,
199,207,31,7,45,239,129,127,94,9,45,126,244,144,213,191,16,244,241,8,214,135,60,31,
102,183,177,132,225,15,173,63,163,223,135,31,208,103,66,127,101,69,242,249,0,219,143,210,
154,126,63,49,233,29,120,223,170,36,69,97,10,33,88,255,59,1,166,143,176,254,69,13,
235,211,199,242,162,0,253,200,245,213,155,33,131,53,14,235,240,144,167,166,111,226,177,19,
120,174,181,192,21,40,127,60,75,234,174,147,76,239,35,207,125,113,153,182,190,200,183,25,
182,91,224,225,195,106,111,199,21,140,132,209,32,139,109,201,5,15,155,169,181,215,28,208,
162,3,38,223,145,212,71,46,94,33,138,240,61,65,186,167,158,190,151,229,2,140,113,17,
16,167,208,128,31,9,220,191,233,114,188,77,123,113,134,100,149,131,249,6,124,130,101,55,
240,236,221,10,144,240,10,191,238,232,13,28,156,187,6,56,198,98,225,33,190,192,187,132,
0,117,175,63,26,225,10,35,226,249,132,77,160,222,195,185,116,144,43,241,32,55,167,8,
76,135,134,162,2,203,46,22,133,49,160,111,124,244,130,235,228,50,228,42,16,250,180,175,
239,153,193,11,150,169,14,19,164,228,200,7,49,33,236,121,244,211,78,19,180,154,148,17,
80,84,128,142,154,90,218,188,142,50,142,112,164,171,144,114,188,176,138,109,60,74,152,251,
1,11,33,60,59,130,245,208,127,255,243,175,175,255,201,71,44,128,125,111,9,216,79,213,
153,152,192,135,76,61,177,162,89,68,59,110,181,88,178,210,134,250,254,110,16,73,119,168,
41,0,159,12,43,139,56,100,217,129,18,134,222,64,113,2,177,236,120,126,4,238,87,168,
240,64,1,43,37,72,16,14,70,109,1,132,246,225,207,42,254,141,215,124,12,159,144,195,
135,19,201,215,255,128,129,253,215,65,173,237,239,255,254,154,145,253,208,198,80,159,233,162,
91,82,168,28,51,34,147,77,187,65,108,73,100,19,162,159,67,74,172,213,235,130,199,44,
16,250,160,57,96,81,119,0,203,185,123,168,245,224,88,151,160,139,138,24,36,60,80,167,
116,94,159,111,6,143,138,168,53,128,5,35,24,3,224,59,86,241,70,92,160,24,149,126,
7,227,171,9,209,247,146,206,25,100,184,124,24,224,115,191,152,77,133,219,237,216,135,76,
177,51,205,62,204,151,137,209,150,253,79,224,182,239,127,254,121,132,250,191,29,160,126,114,
69,39,51,41,199,80,92,99,223,37,149,66,249,180,161,203,139,116,218,58,228,82,181,94,
4,251,235,164,108,30,26,94,102,35,244,205,112,209,100,204,66,130,250,241,218,145,116,83,
112,84,143,214,103,24,235,33,254,89,231,248,85,123,104,104,168,127,24,233,77,9,221,81,
33,192,48,123,236,221,7,112,203,117,201,77,199,209,68,248,226,229,197,71,135,70,200,217,
218,9,140,81,103,167,112,89,15,223,156,62,185,249,102,102,244,57,51,22,139,207,98,20,
20,249,251,104,150,44,153,252,80,79,91,73,75,214,42,215,153,51,159,207,22,230,49,138,
74,117,138,49,137,32,74,40,99,232,99,186,73,156,156,246,248,225,249,235,46,192,255,94,
128,199,21,49,155,90,178,250,113,65,25,163,173,84,246,29,35,227,251,114,250,35,30,35,
155,87,251,126,72,99,105,183,238,116,121,118,163,38,155,238,2,33,163,196,13,32,208,69,
29,126,153,58,60,206,93,27,22,239,204,71,107,157,27,179,19,24,23,174,194,199,250,250,
225,199,31,31,202,2,235,92,187,19,243,152,118,142,148,173,14,231,4,40,144,210,127,137,
74,116,72,88,229,188,130,188,179,97,127,217,114,248,28,98,78,44,76,13,236,75,148,100,
41,204,129,108,222,165,171,148,195,0,6,216,1,212,128,175,44,151,100,193,29,149,52,62,
222,238,243,216,224,139,243,61,153,106,172,165,13,103,42,223,199,241,3,33,252,174,133,187,
220,245,234,25,162,225,103,20,198,31,38,166,225,169,227,191,109,195,43,71,98,166,13,228,
84,224,16,109,96,187,124,246,66,233,94,64,163,89,149,1,86,89,179,149,227,135,58,175,
255,248,4,230,222,239,95,186,116,105,242,230,27,191,185,241,251,175,190,122,231,157,126,127,
52,68,93,134,216,130,224,76,178,127,74,150,150,142,231,183,22,48,175,97,55,36,165,98,
11,246,84,234,92,90,167,205,148,226,98,198,203,94,18,33,122,195,61,165,153,46,38,12,
217,80,169,3,225,200,2,162,239,84,82,192,60,150,41,23,46,151,93,179,128,13,86,22,
11,8,209,179,20,26,143,170,164,207,64,50,41,244,204,195,104,139,243,146,31,161,248,70,
24,57,189,124,150,131,206,134,31,13,10,71,36,125,67,117,41,170,42,114,118,162,104,83,
216,5,51,236,67,35,42,234,83,205,110,110,143,160,244,252,236,104,127,251,69,140,166,62,
220,129,91,122,233,240,167,31,252,100,227,250,245,72,8,39,182,193,80,0,24,182,29,108,
219,22,150,53,186,208,74,170,180,23,188,187,82,165,78,86,43,170,118,217,105,235,220,196,
166,59,214,250,152,227,38,92,25,101,50,18,131,164,204,163,103,38,157,3,68,31,156,129,
163,133,61,49,107,28,40,46,68,30,29,243,57,241,163,170,230,41,112,82,66,234,124,104,
176,208,95,169,97,5,210,91,97,142,61,186,65,8,193,229,132,157,41,126,189,167,248,117,
168,207,129,32,1,107,31,169,128,163,220,234,153,15,144,59,223,44,10,119,37,210,168,141,
247,230,25,174,251,68,223,101,229,4,234,72,35,47,168,94,156,0,192,248,230,147,39,30,
57,122,123,237,238,236,147,109,152,159,55,151,150,246,110,79,214,183,254,246,231,253,96,247,
238,68,53,103,170,223,35,87,45,215,212,211,139,240,146,41,116,161,227,130,95,101,63,108,
115,131,40,84,215,42,179,128,176,31,70,104,35,226,189,54,213,0,70,143,77,235,99,89,
150,87,88,179,240,47,181,121,134,137,188,76,41,28,36,76,15,131,37,110,192,130,18,5,
132,49,125,62,98,236,50,172,16,76,221,13,229,15,64,124,3,82,85,231,185,213,138,77,
108,0,231,66,2,154,191,10,130,28,168,155,69,229,11,62,20,156,177,68,148,247,50,65,
239,10,100,77,2,33,30,77,83,28,105,148,81,65,62,71,51,249,81,117,115,192,131,150,
10,249,134,167,163,20,65,225,26,197,97,98,7,162,156,65,108,44,202,1,140,12,3,227,
167,24,5,238,255,96,50,57,124,76,73,25,120,245,155,108,174,4,229,56,35,201,109,200,
130,94,137,32,186,134,95,130,109,132,33,178,130,164,197,163,12,3,122,44,12,199,171,76,
27,22,46,209,129,108,50,100,164,112,72,9,226,100,165,240,168,242,145,69,57,112,229,143,
51,217,162,236,108,65,177,174,236,127,249,251,145,44,111,16,230,106,96,150,30,231,209,32,
193,197,21,125,138,140,177,15,132,90,168,78,128,206,92,40,148,173,112,69,141,111,231,65,
146,68,60,232,59,105,224,12,255,30,162,94,166,204,155,132,121,79,225,230,189,146,48,239,
5,194,28,243,76,76,152,83,49,157,34,204,131,81,163,10,43,92,32,204,109,34,204,101,
241,48,35,153,62,172,184,147,176,74,200,98,160,84,92,6,115,200,139,189,155,185,114,166,
29,37,166,211,254,36,180,192,35,182,85,47,116,46,72,70,240,206,34,85,216,159,158,156,
226,147,112,115,182,125,243,0,102,174,71,95,248,245,175,54,159,154,188,181,62,115,185,88,
215,39,0,151,5,143,242,244,43,28,11,85,61,184,0,114,227,19,36,173,199,115,74,85,
77,189,46,86,94,98,139,179,54,78,183,85,144,33,72,216,96,228,22,115,157,178,101,9,
154,32,32,226,240,9,246,67,249,180,209,88,10,103,142,207,21,78,203,178,223,87,252,125,
27,91,244,229,84,250,9,13,101,19,254,34,134,2,153,159,234,122,69,199,90,167,64,234,
72,148,132,74,86,60,61,122,141,154,9,86,64,231,117,185,75,152,16,222,208,175,251,12,
148,247,88,197,83,3,229,169,102,136,148,155,108,4,202,83,121,176,119,10,40,231,39,146,
241,181,80,228,84,119,139,13,43,157,246,197,240,67,0,228,205,177,218,250,57,227,179,208,
203,17,62,201,35,26,155,135,194,68,22,19,235,167,168,107,240,206,233,189,217,157,211,217,
4,94,63,119,252,210,163,87,174,76,38,147,127,76,167,60,74,243,72,29,162,75,59,79,
39,41,209,49,78,207,156,114,171,222,100,73,36,105,110,44,11,239,243,102,72,97,108,89,
188,174,76,225,73,19,124,59,17,91,244,152,35,196,5,163,2,202,227,92,227,57,104,8,
210,31,105,173,200,79,79,213,145,45,23,148,242,248,168,184,91,95,88,167,42,5,12,215,
136,224,68,179,189,4,149,179,150,75,132,202,85,127,172,165,188,129,0,202,235,12,148,215,
5,80,94,116,231,26,243,71,88,225,143,25,104,4,204,189,43,84,176,34,80,238,108,40,
186,201,232,100,55,215,22,137,31,44,41,243,240,222,240,48,214,225,140,187,174,36,145,189,
252,93,106,84,141,153,162,104,95,143,53,151,47,159,108,31,109,220,194,176,225,117,92,184,
118,118,151,174,76,186,159,61,253,220,250,226,226,181,47,190,120,247,90,191,200,222,102,242,
136,58,123,46,56,204,146,43,202,61,39,7,156,89,189,69,87,187,26,237,2,86,56,113,
58,86,249,117,156,96,102,159,121,33,43,102,99,150,36,149,202,91,105,208,77,43,156,24,
103,210,155,156,247,13,185,47,23,197,40,36,117,159,21,85,114,22,206,43,171,15,189,156,
40,33,192,60,52,36,196,219,149,136,119,183,193,202,106,5,34,189,27,21,123,29,151,40,
83,46,178,182,26,249,142,108,146,48,51,202,54,224,177,96,1,205,181,115,41,161,210,61,
242,242,55,210,211,146,23,204,114,219,175,145,31,147,99,31,187,179,134,177,15,119,75,94,
187,247,42,176,52,27,179,135,175,111,188,128,125,206,117,255,250,163,231,159,58,156,28,30,
238,110,78,55,191,43,187,87,143,248,109,173,71,205,67,162,50,29,118,18,128,203,92,170,
14,24,155,133,53,193,132,186,193,205,42,31,16,43,237,88,13,119,57,86,142,37,64,163,
34,57,227,240,83,120,13,37,4,49,121,51,25,131,194,212,45,109,54,120,108,96,28,13,
251,104,147,56,91,49,205,52,12,101,210,248,151,229,54,4,106,169,215,47,54,118,239,60,
141,241,235,128,180,138,250,82,65,117,203,185,177,39,251,40,98,29,146,226,118,214,54,93,
226,149,207,149,171,67,87,234,234,240,111,200,66,181,220,69,142,97,94,220,248,227,218,246,
236,236,244,38,206,3,31,173,63,53,217,121,255,123,57,212,77,86,106,106,52,74,35,209,
80,34,213,66,26,50,63,224,110,40,165,210,230,145,224,98,225,47,20,83,139,72,52,8,
245,9,95,62,99,139,209,76,120,195,74,8,66,27,82,98,74,141,71,182,152,96,117,169,
164,25,249,218,4,26,26,93,238,44,137,54,121,134,121,65,233,157,210,169,104,230,49,132,
236,155,85,201,65,39,177,76,87,102,13,68,229,113,28,189,154,126,233,243,16,236,92,95,
111,26,182,151,244,175,9,185,230,126,41,144,107,37,88,224,27,18,41,82,218,199,59,149,
208,9,82,40,65,101,138,182,26,183,103,7,183,78,206,182,7,119,120,191,241,198,234,250,
250,244,234,206,78,191,159,149,186,176,207,13,253,55,236,24,200,188,177,107,174,107,114,210,
32,14,59,122,149,95,86,226,106,186,162,37,129,40,156,96,141,97,222,154,70,164,132,144,
201,36,95,165,169,72,35,238,114,20,121,76,147,155,168,69,20,205,103,33,138,8,22,168,
28,114,105,174,152,188,113,104,93,232,125,193,103,91,165,234,80,103,211,206,40,160,33,178,
66,45,14,97,174,233,85,215,80,73,96,157,183,114,218,205,114,123,94,77,80,195,34,58,
95,227,157,243,15,79,30,154,173,237,223,189,71,64,202,248,241,199,39,87,63,123,227,100,
90,107,197,159,58,248,22,101,64,251,66,3,208,246,2,208,254,70,205,192,162,143,251,121,
233,71,229,101,37,68,83,141,145,54,210,153,62,11,105,122,105,35,29,131,119,43,185,54,
61,83,102,9,53,103,117,118,42,217,103,73,195,64,219,74,117,23,172,70,215,107,160,59,
137,53,176,140,124,171,99,93,96,136,76,195,223,84,221,245,98,115,134,51,176,212,150,147,
154,204,67,92,126,62,187,180,63,91,217,191,203,198,211,91,151,158,127,99,71,176,213,23,
240,111,165,29,58,108,118,162,66,26,166,176,227,83,144,187,21,207,76,164,113,180,32,157,
172,193,202,28,190,148,140,169,74,208,206,88,43,88,107,241,148,231,218,84,167,130,137,34,
93,231,138,2,176,146,164,119,5,116,22,11,220,52,123,157,200,48,87,82,44,105,156,33,
138,115,24,54,228,147,71,248,178,10,16,201,35,92,139,95,62,198,124,209,209,233,51,111,
191,118,28,106,109,166,151,183,94,185,57,77,170,68,210,225,79,162,216,81,181,45,135,137,
81,74,44,204,253,121,44,243,74,61,211,90,77,197,199,29,54,113,39,132,120,148,225,93,
48,89,86,85,149,224,118,16,173,143,112,162,122,40,53,186,150,33,220,100,108,43,0,54,
113,167,171,98,133,144,208,106,89,111,200,95,80,15,113,109,86,184,182,129,86,187,44,224,
9,85,23,128,151,34,98,74,227,98,233,221,30,161,219,254,218,239,30,142,165,88,63,156,
236,236,8,89,198,33,179,164,105,46,100,73,127,14,57,81,22,99,4,191,151,224,61,79,
85,8,30,217,223,97,146,70,194,178,45,96,111,139,253,170,42,91,169,75,56,186,74,43,
62,137,187,11,0,48,23,212,8,216,185,50,85,195,170,155,97,101,239,106,40,129,238,145,
251,120,94,145,186,80,208,128,201,58,88,207,195,241,15,71,66,103,195,163,0,3,122,163,
67,131,221,127,232,221,0,45,47,142,218,96,229,27,179,39,14,170,179,88,151,117,229,149,
233,78,176,165,247,153,205,13,99,14,161,202,176,61,1,71,55,28,112,74,28,115,107,6,
175,29,199,136,152,4,163,202,167,74,88,159,27,237,251,81,58,105,55,246,147,99,110,186,
129,38,147,132,131,101,15,121,35,60,228,11,251,90,89,32,25,208,229,145,66,151,33,215,
140,124,236,242,18,201,161,44,195,101,26,97,223,18,23,167,229,58,61,123,242,161,153,117,
214,66,197,242,222,181,195,247,166,239,133,43,1,52,178,5,99,248,170,124,244,58,133,1,
180,173,90,104,99,145,122,10,73,134,38,93,28,159,33,41,166,64,86,57,243,12,217,67,
91,146,110,236,232,196,14,31,202,160,125,89,27,180,71,227,159,115,29,63,246,201,207,83,
147,197,75,126,128,84,113,172,193,168,218,239,86,9,138,150,200,51,11,221,104,133,12,81,
128,156,133,188,234,124,86,189,96,225,29,145,198,253,135,143,79,227,213,254,203,75,193,188,
218,48,144,107,99,53,136,107,244,181,24,116,202,188,79,210,105,55,77,209,21,155,114,142,
86,219,125,69,191,113,169,202,98,108,20,33,8,7,118,121,124,243,250,236,129,208,51,166,
83,32,236,144,18,70,226,116,20,72,198,170,82,163,64,165,28,196,115,114,220,180,177,193,
205,96,189,220,29,176,93,101,72,159,139,156,146,35,137,137,62,245,202,20,218,102,199,18,
184,228,200,57,99,119,194,22,78,236,229,131,91,43,38,118,146,115,183,215,175,77,240,100,
100,19,231,33,8,98,245,76,228,144,195,180,7,90,174,65,212,182,17,219,170,118,93,174,
246,123,140,12,247,52,50,28,240,216,216,219,31,57,218,56,142,183,107,186,55,120,250,57,
121,18,222,100,181,4,147,161,254,57,142,222,45,114,59,86,186,33,55,148,204,219,108,203,
3,7,236,184,22,212,149,126,215,225,83,157,32,208,228,140,204,173,223,143,93,239,229,143,
30,251,121,58,177,123,159,78,33,167,181,185,135,211,8,55,22,117,173,230,250,146,23,209,
173,83,94,228,226,47,150,198,163,250,225,124,160,226,233,13,16,48,0,148,8,77,133,227,
89,124,241,198,218,207,66,197,249,194,7,31,76,183,54,55,191,216,156,6,7,238,1,27,
110,143,156,148,4,15,148,185,146,195,210,17,185,107,20,19,72,245,45,188,156,13,253,21,
160,18,123,3,166,126,17,147,13,7,231,23,143,31,125,205,4,176,115,119,186,183,249,46,
121,22,83,3,12,118,201,25,219,58,115,169,167,84,29,160,210,36,181,105,31,207,53,68,
6,163,197,111,51,243,218,19,140,47,30,111,114,86,78,236,38,108,49,62,115,249,232,94,
156,126,102,48,218,76,225,120,13,122,124,195,12,77,39,164,236,9,77,41,227,96,91,70,
203,178,152,175,205,166,89,66,204,174,88,114,169,49,75,247,117,181,236,78,39,43,183,61,
120,243,56,86,72,16,228,59,192,187,117,177,63,22,166,206,151,143,103,183,252,139,108,169,
6,40,215,238,238,222,151,95,126,185,55,214,31,131,185,47,16,78,37,162,181,238,12,68,
65,96,182,17,172,106,0,90,199,232,249,131,190,207,209,35,62,14,178,104,251,60,70,98,
181,20,156,112,250,30,123,157,197,47,118,141,51,85,83,172,86,187,121,97,154,9,201,186,
87,108,83,114,113,9,24,253,49,219,219,139,151,6,4,203,183,55,142,198,68,150,60,2,
179,249,238,238,214,214,230,237,171,232,77,140,254,189,64,46,246,144,69,197,243,91,8,104,
30,130,169,116,81,224,34,65,177,113,119,33,188,198,143,58,184,222,242,69,236,165,250,201,
94,211,244,182,75,104,42,97,216,197,245,190,88,220,25,122,189,52,143,6,118,130,6,118,
146,6,214,251,9,197,138,239,62,118,243,220,171,11,76,178,171,197,67,197,122,78,34,169,
201,65,90,56,174,66,223,33,106,236,193,139,130,15,166,206,115,118,231,58,236,249,119,19,
27,178,181,181,53,45,209,220,1,163,148,227,0,237,142,107,186,41,240,67,233,213,160,150,
204,100,184,182,100,24,141,92,225,2,50,220,197,15,44,252,94,137,171,108,99,127,131,13,
247,192,181,237,180,151,153,101,29,92,24,153,12,148,177,136,73,73,182,60,234,22,226,171,
66,164,160,87,75,41,236,200,160,210,149,58,89,3,146,250,78,178,155,221,249,83,50,34,
7,226,20,27,98,185,181,238,110,240,185,63,88,232,83,119,187,136,47,251,108,162,76,212,
109,29,232,199,216,2,117,43,140,201,209,110,27,173,121,153,188,117,90,166,205,53,164,247,
114,36,104,82,216,151,6,203,82,149,165,144,161,234,22,178,13,112,218,72,226,70,36,159,
96,68,34,147,105,191,137,76,156,25,51,90,235,236,159,46,119,162,163,251,43,183,159,135,
19,233,203,211,64,83,227,177,50,141,214,20,120,63,92,150,94,236,84,197,101,65,204,22,
140,184,163,27,247,88,102,220,6,158,67,145,198,83,211,168,87,168,233,48,210,205,124,22,
242,151,179,110,246,116,125,127,55,176,205,131,200,88,215,162,143,35,70,27,15,103,144,241,
117,60,156,165,248,146,141,133,129,163,133,73,174,142,14,225,168,202,51,70,119,103,192,90,
5,223,140,189,1,190,128,229,80,190,186,60,87,62,160,240,211,157,79,251,250,185,190,216,
3,59,25,236,59,171,161,161,93,121,255,65,110,8,162,166,255,42,126,74,120,239,249,213,
58,52,120,159,108,115,254,207,121,9,185,174,182,65,174,157,111,157,19,36,102,103,71,121,
66,167,237,142,136,67,7,82,178,115,238,96,191,115,55,177,177,175,198,210,139,8,165,10,
232,52,123,44,151,158,203,105,18,51,38,66,164,33,177,99,90,132,38,82,231,8,85,135,
45,80,233,221,51,47,72,195,95,184,114,88,55,70,248,22,165,141,193,44,123,97,185,62,
40,189,102,177,156,196,152,198,199,176,171,19,144,82,117,99,193,52,60,153,159,84,52,226,
47,203,82,221,255,39,195,229,227,54,174,180,17,38,74,179,160,186,247,63,0,254,38,196,
157,123,107,29,199,21,192,181,139,102,39,217,237,173,122,159,186,146,149,22,18,219,177,13,
165,208,200,50,41,45,53,92,57,78,41,165,182,44,43,137,41,113,174,99,11,164,56,54,
126,208,36,13,173,92,131,75,83,72,98,135,70,196,42,132,196,88,198,186,20,250,13,10,
253,0,253,10,253,44,61,175,153,57,51,187,74,250,95,47,30,235,97,89,210,238,206,206,
206,156,57,191,243,187,223,240,127,254,208,3,80,15,27,230,229,97,123,220,240,69,215,89,
225,44,59,222,52,9,227,47,110,73,123,218,4,141,38,214,230,228,69,40,101,75,89,156,
155,129,80,247,255,185,140,48,122,138,91,10,34,109,254,185,0,145,194,15,119,154,103,252,
89,248,95,123,12,150,46,56,168,84,12,206,253,59,238,214,64,178,207,29,240,104,113,241,
103,72,139,98,133,15,71,146,234,180,76,36,192,166,220,66,225,204,196,255,199,139,91,111,
90,132,63,25,168,59,48,100,248,83,24,82,222,57,41,48,106,6,219,205,224,17,198,60,
28,206,66,130,142,138,50,208,10,183,48,187,162,101,134,97,139,24,3,255,205,119,3,220,
25,164,111,206,105,231,77,154,188,241,93,176,146,18,134,69,140,211,148,34,137,85,94,1,
225,31,43,92,13,153,202,205,107,228,137,12,119,17,86,112,133,160,25,208,156,196,189,70,
52,103,100,239,222,13,52,167,253,96,139,124,208,198,187,149,115,163,182,247,49,104,87,150,
206,109,71,91,203,254,46,37,12,3,173,214,33,131,132,151,236,52,146,80,40,153,156,208,
112,142,58,132,112,162,61,53,71,39,52,218,186,0,56,133,191,112,69,228,229,202,123,10,
215,188,122,21,50,216,198,65,93,141,215,229,128,100,215,82,162,134,145,157,0,194,9,208,
6,205,130,101,41,32,219,16,215,146,24,175,203,251,161,177,16,137,89,64,31,177,65,77,
1,56,139,232,133,198,6,95,209,22,244,52,83,110,232,86,92,89,168,135,135,66,174,104,
32,149,81,183,236,65,196,13,46,29,122,30,14,229,234,111,198,227,17,162,30,135,8,45,
86,216,38,209,167,108,91,230,85,189,86,75,138,199,90,85,91,39,16,211,40,202,77,200,
83,162,79,33,158,92,160,142,27,233,95,164,79,225,87,53,218,104,141,177,87,95,50,69,
118,168,200,110,13,192,44,209,167,208,28,166,137,218,104,48,70,19,86,185,33,107,17,120,
48,157,252,28,142,230,211,47,175,226,161,12,126,58,120,237,53,4,104,137,175,132,91,107,
24,167,68,211,70,86,66,253,97,63,207,29,32,102,173,137,168,17,93,194,48,108,25,23,
133,146,5,148,110,113,237,75,181,99,168,133,14,158,193,75,169,236,87,185,36,56,142,55,
115,37,118,250,4,219,120,219,212,81,225,47,71,221,146,46,27,254,66,234,246,7,64,221,
34,190,186,176,16,60,114,110,255,244,171,233,169,251,59,37,99,166,112,51,173,110,3,117,
183,180,244,17,157,143,231,31,124,26,203,142,159,19,217,49,186,165,189,236,184,84,232,186,
187,193,140,46,51,22,167,250,98,74,123,248,148,135,42,201,4,149,155,72,130,27,116,146,
190,41,247,83,38,187,250,218,233,147,39,5,130,140,90,212,82,171,188,246,168,34,217,153,
218,30,202,139,220,91,203,11,122,48,231,136,225,241,188,146,33,172,153,153,162,8,15,54,
54,86,183,219,33,57,18,79,63,44,123,177,166,33,107,172,9,195,193,100,66,208,86,119,
241,171,35,188,181,91,71,37,83,15,8,166,254,116,153,12,30,10,190,122,255,139,99,212,
125,33,17,241,204,231,175,195,251,111,253,106,122,241,208,221,241,104,241,144,125,180,234,212,
180,76,207,69,105,237,73,85,93,19,2,208,122,127,211,138,105,78,22,19,222,82,140,23,
41,39,163,29,165,227,32,1,105,69,59,172,107,44,171,114,75,78,119,228,47,6,79,247,
104,118,228,227,73,70,166,241,21,133,126,241,180,79,79,231,122,241,14,39,13,217,86,161,
88,102,60,254,196,53,166,99,24,178,34,25,245,128,140,212,156,223,223,225,199,68,151,56,
226,6,43,176,210,120,212,50,19,57,49,33,72,198,135,216,96,248,184,191,141,227,32,80,
170,235,83,231,231,190,128,135,238,151,91,31,222,92,58,119,247,238,120,229,144,157,46,62,
225,137,69,175,158,126,229,31,65,185,103,198,116,162,167,110,38,182,90,153,216,4,146,27,
13,38,178,181,18,47,27,122,92,241,146,193,131,4,153,175,46,90,45,233,228,103,88,4,
128,247,6,67,97,114,255,86,21,37,119,185,233,185,202,160,208,9,42,112,233,166,107,226,
104,188,23,24,83,45,232,14,9,66,28,2,87,187,254,30,128,203,82,150,169,202,178,27,
11,17,237,190,38,92,23,117,209,136,183,236,101,15,116,62,130,6,127,164,80,249,253,7,
247,230,33,32,121,225,175,147,147,219,229,71,112,207,252,253,133,171,159,221,186,53,62,117,
234,63,179,48,216,143,52,119,218,235,117,186,186,2,98,105,125,229,155,72,19,25,133,113,
232,105,224,168,144,176,187,142,176,45,204,103,74,126,42,194,112,151,115,16,223,221,48,121,
150,92,142,58,114,104,77,124,82,248,94,66,78,20,136,225,156,93,140,32,23,45,170,121,
184,6,243,194,136,214,94,154,3,175,24,187,111,145,90,150,219,32,244,242,65,44,242,30,
14,185,121,87,51,83,249,44,116,23,162,184,101,105,56,235,240,229,48,81,178,185,78,120,
72,43,183,133,143,34,98,211,101,164,117,105,232,163,70,91,195,80,241,255,228,100,243,171,
39,79,55,87,144,218,191,246,218,143,225,181,250,235,165,203,215,174,73,242,171,207,50,211,
180,86,84,187,63,142,46,155,122,97,117,99,190,65,107,208,16,128,54,238,41,195,199,46,
143,25,58,175,85,132,181,117,163,129,135,23,174,113,249,112,181,133,147,73,222,72,96,255,
98,230,218,101,86,186,51,200,59,219,220,248,22,103,204,116,138,188,156,248,224,18,150,152,
219,60,226,128,51,224,229,158,151,166,6,81,137,230,58,237,176,132,26,177,168,5,54,209,
35,39,175,97,232,45,252,146,207,133,15,134,241,191,12,35,253,119,151,191,61,108,131,119,
27,80,84,155,126,42,185,23,146,200,96,200,194,75,177,169,24,132,26,250,62,54,24,114,
255,186,59,89,187,179,58,217,125,184,55,249,108,15,250,215,202,242,242,242,197,115,215,23,
23,103,223,93,92,92,113,35,129,51,72,40,213,59,219,18,242,100,248,214,189,41,79,11,
108,38,81,128,96,100,240,219,30,150,151,45,106,59,132,239,24,87,196,171,12,76,160,86,
13,241,59,180,220,97,208,217,253,91,98,137,205,85,82,171,179,42,102,190,89,169,107,227,
212,21,89,160,151,145,193,35,34,207,147,233,220,184,39,181,184,205,164,110,109,158,9,181,
58,195,1,78,129,120,90,228,70,22,30,93,92,239,24,134,97,135,58,199,16,188,29,125,
212,51,19,202,30,82,47,3,197,212,64,37,171,251,165,212,120,106,84,155,66,1,168,117,
209,186,137,199,173,250,86,170,77,248,25,73,213,150,60,198,110,56,190,144,183,113,114,227,
107,88,116,44,79,182,63,154,76,46,97,15,123,233,193,123,239,221,248,100,197,14,223,61,
114,35,149,236,184,220,51,183,223,30,83,116,13,201,12,146,104,46,89,6,154,214,179,12,
58,239,143,104,71,144,173,220,44,126,222,103,137,166,179,154,6,45,53,47,42,244,168,252,
219,160,6,146,250,15,203,156,155,205,17,180,107,192,15,114,171,74,172,146,133,152,17,54,
26,233,72,234,62,37,195,36,150,64,241,60,232,52,62,5,51,158,35,66,131,190,54,163,
153,79,199,134,98,12,1,91,171,47,253,47,12,94,253,110,183,27,13,72,80,37,89,170,
161,88,87,235,177,140,178,124,109,217,84,222,68,33,223,77,245,79,34,117,83,98,75,220,
135,123,214,247,103,236,153,170,125,243,122,62,111,48,169,73,30,161,206,32,68,248,121,125,
7,120,130,63,79,54,119,97,91,14,99,58,203,231,222,184,188,50,123,114,253,85,25,228,
108,106,180,116,128,192,126,73,30,234,19,249,62,0,180,218,63,55,122,97,226,108,30,52,
25,21,66,158,58,116,22,74,229,56,170,50,242,161,178,186,199,70,130,76,158,204,235,2,
214,84,196,197,23,39,13,72,104,78,154,6,9,42,13,240,116,97,108,0,151,58,131,146,
179,3,167,36,60,84,51,94,170,196,64,199,131,70,249,236,17,245,104,61,70,74,46,98,
46,69,104,220,57,117,134,20,209,38,21,78,177,205,46,121,68,251,113,144,109,205,76,179,
118,33,241,11,211,58,19,130,102,54,7,150,57,111,21,62,171,81,123,55,76,150,204,45,
114,99,149,50,59,116,68,249,205,77,25,77,215,26,251,179,117,128,76,109,72,105,126,116,
235,92,238,111,0,153,109,154,28,109,211,84,119,13,95,251,193,215,35,46,216,101,197,74,
56,240,232,255,212,159,0,223,219,185,183,185,9,111,54,176,179,47,222,250,209,226,205,103,
127,248,236,244,225,59,223,9,240,63,99,165,141,185,4,10,225,211,43,48,142,119,212,235,
72,134,52,229,160,226,168,123,131,228,115,82,74,34,163,210,82,38,181,150,123,81,152,245,
212,40,86,29,161,85,36,45,246,149,195,80,140,176,97,58,152,139,160,5,243,255,184,17,
131,234,151,91,81,201,143,196,205,26,108,217,182,86,50,70,102,250,134,153,13,49,82,50,
190,87,82,178,83,165,150,27,250,69,159,4,37,7,236,222,72,171,173,129,115,127,59,24,
194,192,163,90,34,105,177,26,92,125,89,143,88,176,36,13,187,101,200,182,41,101,3,200,
150,117,181,172,221,175,168,88,227,75,109,252,27,83,27,136,163,100,225,4,170,240,3,177,
179,101,234,193,24,119,200,46,176,45,123,239,201,164,124,138,117,241,198,55,71,163,155,55,
143,222,80,40,62,71,197,130,169,85,34,72,77,5,124,244,244,56,206,251,113,131,113,40,
12,107,116,121,243,154,175,45,149,36,89,63,46,115,161,67,27,173,245,202,50,169,167,111,
99,152,94,140,238,174,229,153,178,122,121,164,89,167,183,197,110,143,80,193,69,33,5,73,
165,144,192,161,134,14,174,249,63,79,62,213,76,230,223,186,246,96,147,33,172,139,168,113,
36,81,150,76,13,210,225,86,148,173,17,50,15,140,169,130,19,202,240,82,53,15,228,175,
20,235,115,49,169,122,106,14,231,185,217,96,98,137,33,178,66,52,201,255,75,127,174,205,
10,227,133,147,58,185,205,53,223,66,71,12,197,190,146,254,141,48,217,211,243,155,123,235,
216,185,39,107,19,220,164,250,250,202,153,15,62,24,12,78,157,62,125,122,116,214,111,205,
201,59,9,173,88,70,210,222,178,73,59,92,251,109,99,98,65,37,247,90,181,238,119,73,
224,174,46,141,131,125,116,215,141,190,143,220,73,53,139,156,175,233,231,181,135,233,233,44,
247,169,138,84,67,18,253,122,46,130,116,235,87,49,246,23,71,128,93,24,219,221,215,74,
78,132,183,78,84,85,173,54,121,209,196,86,59,246,154,118,26,40,58,203,25,198,121,50,
189,139,53,33,234,84,133,12,66,10,250,90,79,211,238,215,153,252,38,93,249,173,165,165,
162,44,161,166,251,52,153,16,200,82,100,48,168,233,138,73,159,253,96,119,119,178,115,126,
243,222,222,246,6,70,215,23,111,223,190,180,122,240,133,127,149,223,125,231,197,197,173,219,
47,255,227,232,111,143,244,124,122,155,212,225,106,247,106,208,127,84,102,193,40,137,141,246,
14,155,224,189,206,163,148,87,94,242,27,111,22,86,67,120,150,135,236,1,95,63,45,241,
102,215,144,16,157,236,31,234,169,249,86,122,230,185,44,211,39,170,162,213,194,67,207,37,
54,72,86,149,43,191,106,228,51,105,230,176,54,206,90,238,6,238,93,75,194,224,212,203,
29,211,197,41,180,91,219,39,73,6,161,110,48,5,51,44,165,195,78,14,93,60,185,54,
185,240,112,99,103,125,239,238,147,29,140,113,92,25,94,122,126,249,214,241,19,107,107,191,
124,127,244,243,65,39,160,26,244,182,10,245,176,120,202,237,106,74,183,37,147,32,30,4,
187,9,98,91,198,51,151,58,64,234,167,142,161,54,137,137,182,100,226,153,145,137,92,22,
89,162,168,204,146,226,53,130,70,91,19,241,159,101,114,218,227,107,144,16,139,54,204,189,
149,254,71,61,125,10,101,16,118,127,116,230,141,187,230,110,227,51,77,192,13,196,100,60,
155,74,74,25,197,247,123,243,234,58,46,64,214,176,12,150,48,5,7,184,165,79,80,234,
211,149,201,246,235,151,169,36,216,58,126,248,210,249,181,23,151,143,159,63,81,190,149,181,
107,197,120,2,254,76,227,129,158,227,241,14,113,25,111,79,52,61,110,203,164,240,163,53,
81,45,73,29,40,79,31,54,241,11,130,189,113,8,177,113,161,214,92,45,42,244,184,122,
144,75,37,254,170,127,212,215,63,97,28,34,11,70,28,33,247,95,207,108,71,152,167,84,
169,143,154,202,161,166,223,195,236,27,145,175,135,65,26,106,170,52,117,168,102,244,57,140,
35,110,187,111,224,250,199,153,201,206,217,43,59,107,147,39,123,20,29,56,223,185,177,242,
229,120,52,58,210,58,124,104,241,224,76,213,210,18,40,33,46,91,17,113,153,116,17,21,
157,44,93,205,36,141,44,235,113,186,73,79,167,236,77,9,202,226,42,207,42,207,95,158,
26,173,172,105,216,75,108,212,64,37,52,1,237,148,155,38,171,147,219,32,116,51,139,156,
170,23,24,217,90,143,234,105,165,65,239,220,236,147,26,167,178,61,227,192,130,174,104,42,
57,84,112,201,64,73,235,88,89,169,41,21,19,115,235,123,95,111,175,65,184,139,115,164,
78,229,207,156,179,135,151,14,95,248,137,118,193,119,251,174,54,134,132,186,40,206,175,6,
95,107,26,232,49,169,241,36,131,183,11,155,39,174,79,191,152,137,0,171,134,71,118,99,
81,210,44,236,177,39,134,226,244,203,140,204,211,146,165,129,206,138,165,247,242,74,76,209,
166,246,253,76,202,185,152,111,98,138,226,197,165,182,104,75,97,60,171,22,172,112,101,92,
21,104,119,181,250,201,67,250,46,217,42,30,79,30,239,60,121,194,245,225,1,161,56,117,
250,111,31,39,57,203,5,228,131,245,185,117,250,152,180,36,215,207,163,129,248,52,238,7,
121,113,223,197,46,3,128,27,226,248,125,206,133,43,121,253,196,127,185,157,204,130,243,68,
48,215,148,60,212,165,243,222,170,53,106,228,210,204,242,44,215,31,155,60,168,135,85,144,
35,113,199,167,118,98,245,108,175,219,168,19,183,107,150,22,76,145,210,22,30,76,205,19,
182,37,73,252,150,130,36,144,217,198,65,151,204,68,152,89,192,139,53,249,16,39,40,216,
104,22,215,225,205,78,44,151,12,231,93,12,197,120,218,235,160,244,230,231,127,220,220,152,
72,74,246,248,226,120,245,119,207,31,157,187,76,202,246,46,218,119,177,117,137,188,54,194,
227,98,78,28,94,18,180,242,185,67,151,131,203,56,94,203,129,133,72,216,156,197,68,121,
77,7,94,83,132,39,211,171,44,177,233,122,119,2,95,205,186,204,10,99,3,32,79,34,
91,199,108,223,10,227,134,193,178,62,171,158,137,150,198,196,1,0,150,103,169,115,118,152,
148,70,166,60,212,2,40,157,79,23,223,120,54,182,47,176,108,194,206,226,235,192,44,72,
34,159,17,21,200,23,15,30,110,56,31,200,137,19,163,35,230,200,145,15,125,54,89,205,
221,219,41,185,57,219,49,95,102,248,181,224,119,238,32,193,93,186,51,33,213,46,141,155,
134,228,153,218,46,84,181,233,166,26,242,21,155,80,197,80,172,61,94,213,152,136,245,207,
116,93,142,32,7,86,244,12,163,73,73,189,58,65,69,91,125,22,249,98,127,210,28,50,
244,209,136,75,230,49,231,233,60,172,5,215,141,3,22,91,255,30,189,124,116,252,128,152,
163,162,197,141,94,110,180,193,54,203,23,138,170,169,119,248,210,245,59,18,190,101,111,116,
183,19,246,89,209,17,77,213,31,67,49,132,60,203,234,69,205,243,124,31,53,114,90,153,
176,102,70,206,235,153,15,38,37,41,245,153,147,7,24,226,28,243,219,111,76,246,188,162,
245,214,237,187,75,227,149,35,85,194,207,204,82,167,84,186,100,56,90,252,219,125,136,60,
126,7,205,207,22,205,207,121,150,165,67,156,82,46,169,172,154,60,158,22,52,76,123,226,
186,32,245,148,140,240,38,79,146,58,138,48,73,141,56,1,135,232,182,92,233,184,138,145,
117,234,49,238,37,201,238,111,188,114,101,119,211,157,155,227,48,71,188,116,253,198,210,214,
202,13,206,250,115,13,147,189,201,32,66,13,22,140,11,120,10,172,36,126,24,85,178,194,
61,221,163,199,170,173,195,211,9,99,92,164,152,166,156,184,218,97,121,211,33,31,86,199,
53,55,88,192,27,109,192,221,94,127,242,240,190,67,100,254,57,187,186,122,162,123,99,116,
147,14,74,171,138,225,198,225,134,164,123,223,214,56,251,38,195,185,10,229,218,125,160,234,
40,67,168,81,225,236,104,90,158,225,152,154,118,90,30,113,92,117,96,22,126,215,57,108,
114,60,199,14,174,147,247,131,165,83,167,110,111,189,237,14,128,219,108,169,111,24,125,149,
242,112,56,205,102,105,147,170,116,147,99,160,251,172,76,210,160,162,21,85,209,64,107,85,
69,76,82,16,110,11,237,64,139,220,178,29,167,6,246,30,99,7,97,60,188,180,249,185,
59,208,173,179,103,239,141,151,46,205,209,5,35,184,145,91,110,26,204,227,73,245,173,212,
11,156,84,88,181,13,157,84,211,216,81,111,140,97,81,194,103,189,227,184,227,60,199,115,
202,115,204,163,81,217,123,116,108,79,200,163,147,115,227,235,127,185,232,45,199,146,183,14,
202,161,57,108,223,151,54,167,14,18,155,73,66,40,13,233,16,225,98,69,219,59,251,46,
63,163,98,76,133,191,21,189,3,82,95,188,66,95,64,5,19,147,17,25,207,130,16,211,
199,126,113,232,130,135,56,46,174,172,172,148,215,71,236,60,158,115,220,106,105,162,189,62,
211,68,201,235,74,142,158,77,143,203,212,217,154,103,94,69,237,100,107,162,170,234,83,69,
109,31,104,75,217,120,97,160,133,131,102,96,230,204,228,225,209,11,27,110,50,48,26,141,
14,189,61,94,94,254,240,247,79,223,130,195,176,120,24,72,56,42,133,115,56,166,52,187,
46,175,173,10,147,114,131,58,162,82,234,186,103,53,44,223,197,49,130,180,55,46,174,71,
232,94,84,111,57,148,196,135,119,59,190,100,192,227,221,201,195,87,158,28,117,106,189,171,
43,163,103,14,239,142,175,45,51,191,93,145,88,119,174,221,34,205,112,133,228,242,52,18,
205,85,10,129,27,162,189,103,171,169,150,204,209,48,206,75,190,16,153,77,105,180,53,215,
155,203,245,5,188,84,106,81,113,30,163,99,232,62,180,234,106,101,202,157,28,138,109,40,
71,107,131,205,187,82,130,107,23,12,197,211,3,116,183,120,76,5,104,140,132,214,50,13,
157,236,236,236,60,59,37,32,201,96,48,58,62,215,99,210,27,254,83,71,64,99,212,12,
87,72,210,194,249,67,162,155,156,152,46,235,12,190,102,182,85,133,164,227,78,193,150,107,
231,213,8,216,213,52,211,241,160,189,6,223,115,167,35,165,9,240,200,225,89,222,153,19,
34,153,82,118,145,150,135,121,44,224,183,101,109,63,163,238,129,136,114,88,21,254,215,16,
159,9,226,241,6,165,100,211,166,93,16,227,250,155,78,231,235,210,237,134,245,42,232,92,
183,34,140,150,207,51,141,147,247,183,239,79,214,31,21,110,67,245,218,232,205,87,23,95,
124,51,150,14,87,8,120,47,180,53,144,91,9,135,75,13,109,185,157,185,8,220,198,158,
34,144,182,125,78,228,183,77,80,182,122,224,133,232,113,154,61,145,164,64,234,162,157,146,
96,19,233,38,3,150,220,242,153,254,58,149,64,137,80,168,210,64,199,9,106,207,76,238,
108,78,46,123,60,121,235,147,225,240,253,143,153,25,8,13,121,247,8,178,197,90,2,240,
69,112,248,164,168,197,186,1,238,236,244,240,142,22,20,152,112,247,130,0,221,217,136,190,
103,93,50,162,236,179,14,111,199,142,130,107,1,236,193,42,142,101,160,55,218,104,40,79,
171,93,152,60,234,61,162,89,173,18,253,188,70,217,133,208,219,133,84,214,163,254,126,248,
248,157,227,139,168,3,126,174,13,102,228,133,54,16,201,11,29,86,2,183,88,29,140,192,
185,65,224,156,175,46,246,138,144,222,130,245,36,172,73,35,117,241,154,33,173,87,80,255,
189,8,42,87,182,227,204,89,234,113,217,47,182,227,155,91,7,75,254,29,230,28,109,237,
193,119,154,74,66,254,159,191,89,224,190,110,177,89,151,94,40,41,70,175,174,234,45,29,
68,234,61,217,123,12,6,105,249,57,227,86,44,69,171,82,46,29,29,42,194,127,211,112,
132,80,184,35,166,145,180,134,39,68,15,236,128,11,69,209,91,40,170,222,194,84,248,33,
254,149,20,61,88,112,244,127,91,10,90,184,239,133,72,54,120,124,29,137,157,55,125,143,
14,21,247,160,162,14,112,204,61,240,181,183,167,241,166,109,97,38,247,124,27,27,164,252,
183,49,67,172,61,221,195,92,220,121,250,7,241,190,62,154,14,160,246,212,245,196,252,219,
104,250,85,102,223,8,186,198,143,23,230,22,58,109,248,92,15,5,137,190,174,212,157,189,
92,249,101,175,27,149,96,226,57,44,181,171,23,101,208,74,238,177,45,164,206,80,131,152,
23,113,244,12,134,38,212,222,225,139,127,204,47,34,67,236,228,211,180,216,109,68,29,192,
235,255,69,72,127,175,225,115,103,155,177,233,162,33,140,84,121,73,252,127,1,242,39,220,
157,223,143,92,101,25,199,103,14,115,206,209,115,56,93,207,217,153,157,78,59,203,18,98,
81,171,137,87,36,114,101,149,120,97,34,81,126,108,197,26,11,109,83,148,165,180,17,44,
77,8,41,107,98,131,23,130,189,16,46,48,34,36,180,118,39,120,83,238,212,68,19,49,
34,55,162,247,8,127,138,207,207,247,125,222,247,156,105,119,219,221,82,250,166,79,119,103,
102,127,204,190,207,243,254,126,159,207,183,235,135,95,186,146,74,46,75,229,214,100,254,196,
146,36,112,173,210,238,197,142,159,241,66,164,180,59,180,106,65,220,126,80,138,214,103,77,
207,58,126,200,46,248,190,93,195,160,176,20,47,203,241,42,78,71,173,140,165,121,247,119,
101,98,187,63,140,51,19,135,29,89,214,181,201,178,126,44,105,251,225,205,35,32,214,107,
181,122,239,96,113,94,212,202,29,161,78,238,216,165,84,163,44,184,75,169,134,4,187,125,
203,154,84,77,201,187,240,149,46,107,123,85,5,90,123,251,32,11,12,156,198,57,190,43,
123,213,244,250,180,203,92,214,111,125,248,9,87,123,229,190,44,169,34,41,218,241,226,166,
203,210,146,55,123,165,57,184,222,28,37,248,192,27,209,119,254,240,204,165,83,31,121,244,
135,189,71,30,241,169,202,203,152,170,188,251,234,191,61,250,77,139,139,75,87,42,238,55,
255,102,118,80,127,243,125,135,15,65,10,43,9,218,26,69,216,205,252,237,221,127,237,230,
10,202,167,175,242,59,57,68,85,1,211,112,120,27,211,19,119,124,155,11,102,193,98,34,
44,83,117,192,57,38,79,120,239,210,226,86,222,223,182,148,253,159,233,29,88,77,41,239,
253,80,202,148,154,222,99,251,248,181,39,185,141,218,8,223,19,133,188,111,65,43,43,123,
48,183,119,186,60,161,154,155,251,254,57,37,64,244,65,75,20,176,196,27,15,13,105,198,
242,202,128,235,30,175,215,55,141,200,209,185,120,131,67,154,209,117,252,181,187,231,36,25,
93,237,113,144,124,180,31,83,48,70,148,59,187,54,194,101,9,220,252,57,241,34,246,177,
167,110,135,242,51,20,13,23,36,68,165,119,61,106,33,85,179,226,194,120,12,34,149,35,
177,205,54,202,28,211,29,10,201,137,38,13,65,21,37,129,58,20,73,213,10,247,36,72,
195,15,19,240,81,117,184,105,28,172,98,74,228,8,232,174,1,83,161,98,43,25,3,26,
72,105,152,1,13,77,163,45,142,159,191,166,58,14,42,48,76,1,108,223,167,185,222,2,
254,248,222,198,106,31,242,50,103,179,17,38,160,67,31,112,228,240,161,93,88,254,8,127,
231,59,239,188,99,245,199,105,178,111,198,11,102,177,65,206,166,177,107,40,152,39,69,218,
227,164,77,38,208,99,76,156,46,68,218,81,143,247,240,53,57,219,37,112,29,50,103,251,
192,31,0,182,69,133,162,222,120,220,141,163,152,190,51,132,46,43,39,77,130,138,247,124,
42,253,10,200,52,133,86,1,77,3,120,11,13,80,11,38,227,235,234,18,156,203,188,171,
182,219,101,155,114,233,161,17,172,64,208,155,111,16,82,224,228,218,29,216,188,110,63,13,
118,230,76,169,55,97,157,138,79,64,159,216,14,143,94,205,225,9,242,150,11,93,122,201,
237,79,76,157,206,11,119,137,81,20,14,139,10,133,197,129,21,128,3,58,170,92,15,72,
205,115,128,187,14,148,21,87,193,116,53,235,203,146,31,14,126,82,242,186,242,24,120,187,
140,51,224,168,113,19,63,70,154,53,236,168,195,207,5,86,195,24,206,6,112,143,186,65,
186,233,72,84,234,213,174,179,184,76,204,27,28,8,91,137,152,3,27,107,171,128,88,3,
105,147,3,12,161,56,241,119,105,246,171,103,206,216,30,160,106,229,117,97,61,2,2,200,
216,141,45,146,207,134,219,118,252,175,112,55,128,229,2,152,21,157,78,56,83,184,202,185,
211,167,99,66,136,169,30,238,108,53,176,46,196,101,45,46,4,122,156,95,143,48,182,41,
162,103,208,96,117,155,77,193,224,234,121,147,65,94,46,27,17,79,84,81,129,143,157,50,
100,38,240,45,36,108,92,184,11,134,107,112,228,49,226,128,134,195,48,6,25,142,22,227,
109,152,135,180,28,26,189,182,20,221,182,189,217,11,245,96,179,131,41,105,132,174,115,60,
158,122,242,69,28,147,30,124,246,217,170,85,110,166,104,156,171,222,41,189,30,240,193,115,
66,238,251,75,29,86,210,88,164,26,120,220,203,57,151,84,179,74,197,10,209,132,19,33,
105,218,96,109,76,153,44,195,41,12,76,155,27,128,208,64,184,53,24,177,64,67,201,225,
67,142,56,39,210,148,131,208,132,15,96,212,9,18,92,9,130,191,15,144,159,1,170,214,
195,150,203,116,0,39,58,176,93,66,36,27,44,43,98,99,141,94,177,237,45,110,252,116,
195,105,156,53,121,171,21,236,125,47,204,214,94,153,105,25,225,120,253,95,12,236,203,151,
47,111,50,218,71,108,59,50,88,111,71,193,123,124,125,140,254,162,147,227,239,205,9,137,
203,120,142,247,116,28,164,197,103,122,228,114,161,30,231,241,216,151,163,178,113,137,223,139,
205,1,39,226,116,235,147,120,143,77,221,240,67,154,178,67,67,32,69,66,108,6,140,73,
169,253,105,19,26,242,110,144,84,203,215,86,154,65,54,92,201,154,149,21,92,14,79,245,
63,99,218,10,38,98,219,211,2,130,62,219,10,40,7,211,138,142,174,254,166,158,103,108,
71,89,163,214,50,187,168,141,101,13,22,222,151,159,122,237,213,242,163,143,62,138,206,37,
234,80,78,155,39,182,198,154,197,79,111,97,41,105,39,222,210,65,165,235,39,73,120,23,
36,224,145,203,217,129,236,54,203,201,151,222,60,213,3,4,157,47,225,190,48,206,103,114,
159,105,156,26,190,168,63,127,48,247,118,4,211,45,46,168,68,246,217,181,77,50,229,195,
41,47,45,46,19,153,31,141,183,105,158,20,204,197,151,110,229,86,178,233,182,212,243,195,
206,140,54,177,238,123,234,137,119,63,134,34,122,69,1,65,36,48,218,39,241,246,41,108,
67,9,141,73,139,9,141,75,65,187,105,107,94,230,1,105,136,145,92,153,5,219,49,208,
206,100,168,242,227,74,143,65,228,216,179,161,180,85,120,217,183,9,213,240,245,50,190,8,
247,50,220,12,88,67,44,212,29,204,84,155,206,93,194,154,118,138,235,90,132,68,163,97,
243,129,70,133,235,141,201,112,72,64,73,106,67,219,180,166,237,222,249,136,169,67,183,246,
172,45,104,59,7,97,39,226,236,175,126,73,77,199,31,209,212,30,190,83,87,126,202,22,
54,164,79,93,195,9,229,126,28,44,173,239,114,124,59,213,255,58,145,43,121,152,174,41,
220,11,230,211,226,245,92,66,151,226,173,114,69,205,224,125,0,148,32,48,37,27,68,101,
33,42,80,199,248,159,224,11,81,162,181,196,255,212,43,138,46,213,94,14,155,139,237,218,
220,86,208,104,135,154,78,56,44,45,133,43,249,91,163,169,60,108,154,10,158,241,156,124,
251,210,255,160,180,214,54,102,99,217,10,125,104,167,119,179,206,196,104,7,42,15,47,168,
170,158,183,201,159,42,226,220,217,121,226,190,115,16,8,196,77,118,220,57,188,167,63,216,
82,41,165,65,236,177,173,99,143,49,169,123,38,56,225,127,94,109,94,155,135,220,151,108,
55,141,102,135,218,70,247,254,192,156,157,175,121,101,233,230,105,10,184,124,209,197,11,158,
132,157,248,215,63,254,13,37,76,113,213,214,16,14,27,182,220,152,208,166,69,123,175,232,
147,212,64,40,239,233,22,226,108,97,142,117,113,45,37,24,5,108,130,53,142,6,54,142,
231,132,253,130,181,40,178,241,176,117,193,26,195,202,106,4,150,33,69,152,24,220,165,80,
5,24,200,77,33,238,134,235,102,71,183,189,182,178,49,16,157,176,186,61,178,79,118,172,
192,197,196,129,213,96,62,212,123,240,229,151,222,127,239,221,160,163,215,157,22,115,237,164,
106,173,210,183,26,221,120,4,0,157,48,164,5,74,86,96,40,188,216,247,250,139,122,169,
183,21,189,193,4,164,184,238,146,75,146,156,32,245,18,157,187,16,90,57,217,84,244,6,
101,207,158,232,9,228,252,150,44,114,82,49,131,188,98,226,19,155,141,92,186,31,174,145,
219,176,125,114,101,119,199,28,103,233,134,116,188,189,213,13,237,119,233,154,9,132,229,251,
239,125,136,37,184,86,85,133,87,162,162,208,28,118,68,103,74,219,250,9,205,136,195,36,
112,143,150,237,89,130,128,75,80,238,41,49,34,220,226,207,163,78,241,186,163,81,142,209,
253,113,58,67,27,149,113,215,17,140,28,137,229,66,87,52,226,44,154,251,206,90,215,159,
188,97,84,249,100,214,42,200,151,9,55,173,27,141,66,178,209,39,213,143,238,92,180,125,
137,175,63,107,87,72,25,140,247,158,124,249,3,44,193,117,187,42,10,172,48,182,10,238,
217,32,213,86,196,128,205,166,158,108,230,145,126,143,75,171,201,101,151,60,177,98,15,253,
32,224,122,184,157,142,70,236,48,219,243,117,35,124,174,97,12,135,107,27,204,164,163,9,
175,198,125,42,61,162,135,134,82,236,37,193,66,46,195,227,125,58,229,55,32,175,170,180,
116,127,67,210,246,40,187,240,78,122,195,10,32,108,163,157,220,244,240,55,118,118,47,237,
208,138,109,63,222,210,94,15,58,174,222,7,127,251,203,219,231,207,199,139,167,178,50,219,
66,102,202,88,133,145,37,148,197,156,84,32,114,209,25,16,37,40,183,203,101,121,40,110,
189,30,129,223,194,131,27,9,179,158,103,201,113,132,65,50,77,159,205,50,142,162,78,46,
34,246,25,176,152,193,29,198,157,97,28,176,186,61,173,223,139,187,219,162,51,65,150,133,
90,72,101,176,127,166,20,57,27,114,87,43,168,53,227,204,247,99,186,32,186,202,24,184,
59,94,193,236,116,175,52,147,68,32,142,36,246,210,47,214,35,40,164,235,146,220,216,23,
31,56,90,230,67,237,152,15,152,54,143,172,7,129,167,205,71,247,25,87,71,252,81,15,
243,150,253,35,201,157,166,254,131,211,219,123,241,188,142,89,133,202,200,166,244,45,98,35,
114,228,169,26,73,39,156,102,14,92,50,254,250,152,252,22,16,142,58,134,106,85,55,33,
134,133,201,226,82,6,72,91,248,175,170,2,98,161,189,110,199,135,144,35,115,104,82,65,
190,247,18,37,181,139,221,108,187,61,20,101,151,102,175,113,152,177,167,78,219,46,186,118,
119,206,135,98,117,199,2,0,130,171,242,102,51,252,73,133,126,81,224,200,4,20,233,232,
27,58,23,150,57,11,221,165,134,251,223,79,188,132,83,210,21,100,115,10,7,157,11,188,
24,249,101,243,116,109,190,167,203,72,54,212,0,205,37,236,146,141,54,96,241,220,10,243,
229,78,119,49,20,152,244,252,5,151,9,148,197,114,147,129,8,167,100,11,5,233,56,116,
78,135,8,5,223,189,169,115,71,98,90,44,251,130,181,228,249,185,8,141,177,165,199,248,
217,156,215,195,223,103,94,151,160,59,132,97,183,42,42,161,247,222,115,207,185,159,191,240,
124,212,123,85,241,14,163,189,202,202,47,70,161,167,253,27,162,80,22,139,22,244,56,28,
177,180,87,208,254,203,43,173,121,246,130,71,157,96,191,214,223,98,46,75,159,56,194,30,
237,225,132,126,20,96,145,122,137,123,233,255,82,233,19,157,216,144,87,112,12,225,20,22,
4,17,170,38,90,49,201,54,180,33,84,138,247,97,71,162,66,138,229,210,73,27,196,21,
153,28,6,99,112,177,141,118,55,2,179,216,109,204,21,164,36,128,205,88,56,236,226,133,
115,36,30,198,153,18,95,249,209,119,15,127,231,244,233,120,201,102,253,74,172,72,179,149,
44,7,210,248,62,198,106,35,233,78,212,98,7,139,98,157,102,82,118,137,126,199,212,168,
30,119,43,220,181,108,193,199,125,187,139,209,129,192,137,88,214,130,25,107,225,195,218,121,
229,65,183,208,230,135,149,97,70,172,220,116,151,238,68,15,238,101,108,42,117,12,210,238,
66,125,54,26,51,130,228,34,105,122,204,138,87,238,94,115,130,175,199,143,159,125,110,97,
223,198,209,184,195,31,198,190,115,126,169,33,237,184,166,49,96,44,230,135,3,106,155,205,
34,220,250,109,28,155,154,64,243,86,177,39,74,119,13,192,37,45,202,163,35,219,196,252,
238,77,120,45,196,237,36,33,95,42,230,130,166,33,149,217,145,68,58,216,110,17,62,44,
232,234,213,44,78,136,60,103,218,24,207,85,185,250,26,50,193,20,141,247,186,50,227,201,
225,210,133,139,175,58,109,201,213,213,7,238,111,62,254,184,227,240,217,237,225,5,205,74,
79,180,193,93,120,113,86,172,214,136,96,11,93,135,216,47,204,96,105,4,99,94,228,89,
214,17,190,193,56,23,102,192,154,215,133,102,40,75,24,104,175,24,23,99,146,23,72,201,
141,253,214,230,96,132,189,22,247,37,33,35,169,31,113,226,250,45,57,183,78,37,163,180,
221,99,202,31,144,176,174,96,154,168,74,180,5,58,58,31,27,38,14,220,31,46,216,160,
170,154,17,55,47,181,189,198,141,123,9,38,19,62,129,8,55,112,237,227,63,216,120,117,
166,185,120,143,223,55,26,125,125,225,173,183,234,118,33,144,174,207,238,8,119,195,240,236,
180,244,86,105,239,60,81,78,143,105,166,8,35,66,18,147,248,23,115,176,3,41,240,107,
40,140,135,3,199,18,177,107,68,1,133,84,129,4,169,49,104,29,124,206,0,128,213,33,
225,217,235,84,244,236,199,76,143,78,90,22,9,125,91,192,81,251,45,19,0,78,44,179,
128,125,178,128,222,74,143,138,198,25,186,122,52,222,139,46,214,46,53,240,179,243,237,165,
131,27,107,23,93,23,187,255,238,252,182,159,158,57,210,110,182,126,93,167,249,15,46,15,
148,174,1,203,110,157,108,176,40,122,105,40,134,238,36,27,147,33,86,43,131,94,55,227,
143,68,232,235,96,139,26,160,133,247,32,94,193,108,208,141,240,23,142,29,9,108,148,38,
224,201,4,249,63,227,34,73,174,204,93,237,190,246,214,209,68,77,117,167,137,69,103,71,
179,237,43,241,190,228,171,178,128,245,20,245,205,228,107,1,31,145,121,23,43,150,38,72,
211,199,76,147,134,12,235,2,76,32,115,174,151,214,25,143,130,133,16,150,252,198,26,234,
196,248,102,124,254,232,97,154,246,4,173,55,22,88,150,197,151,195,46,64,146,211,24,112,
63,108,205,68,34,107,60,194,207,224,169,49,37,69,32,9,15,140,30,20,186,137,66,87,
103,11,129,235,145,19,11,64,186,149,216,22,27,12,22,102,170,88,28,25,254,180,49,76,
72,155,148,85,247,114,239,30,219,189,134,212,191,16,164,152,244,147,126,128,115,236,64,54,
6,17,16,179,24,219,120,110,239,84,235,254,14,185,133,57,33,209,194,157,101,150,42,82,
150,113,23,16,254,76,75,107,166,54,47,1,144,81,173,55,18,8,212,230,39,104,224,123,
50,45,23,193,251,176,35,152,30,95,83,58,231,231,214,255,115,230,204,55,239,191,235,119,
103,141,204,54,43,116,171,94,182,60,95,5,248,141,146,240,79,67,99,19,128,69,2,21,
6,63,35,111,22,152,82,48,158,140,29,47,103,28,224,115,98,143,143,38,138,161,67,92,
33,198,207,8,219,56,93,131,203,248,96,44,148,73,217,68,49,95,30,74,187,164,87,255,
158,68,251,213,238,70,155,149,241,250,216,54,96,132,52,234,207,26,176,26,109,34,63,7,
84,186,139,10,182,23,233,190,185,45,99,241,153,26,23,224,91,136,121,102,12,113,99,150,
201,129,151,102,197,26,44,93,19,161,233,244,63,124,116,56,172,3,176,189,52,108,103,238,
51,121,29,93,233,205,83,189,32,171,141,12,93,4,54,154,128,91,198,248,46,217,59,21,
123,23,220,76,77,30,62,7,17,35,110,242,52,100,139,128,69,83,89,97,212,60,94,53,
182,16,146,65,191,219,6,216,38,109,154,173,121,50,210,236,179,234,85,102,210,236,56,148,
110,101,157,42,99,191,159,116,192,153,178,184,239,54,176,159,76,18,96,156,101,3,117,183,
26,186,26,58,247,130,63,182,188,142,53,10,238,230,230,209,144,219,189,203,209,100,239,245,
208,43,226,230,30,44,93,207,61,125,246,185,219,254,250,216,145,64,192,96,168,186,181,67,
219,145,243,85,16,63,193,14,114,22,164,25,54,174,137,146,43,241,221,140,49,51,8,223,
107,209,104,170,16,60,206,72,74,13,128,169,98,30,2,36,245,219,110,90,33,60,58,73,
58,213,57,29,95,168,213,196,195,75,181,142,214,235,158,10,190,37,233,244,85,102,125,149,
13,200,74,34,185,100,246,125,210,228,26,252,131,205,19,7,88,26,100,35,79,53,60,91,
229,22,49,150,230,105,16,52,228,32,242,213,133,217,122,143,49,33,223,127,232,193,63,252,
233,153,223,171,234,128,90,120,120,55,12,183,27,106,191,219,233,174,22,74,115,172,197,212,
99,218,145,82,46,215,152,30,147,233,242,77,50,187,38,232,46,68,242,32,130,110,82,117,
33,218,19,75,162,183,162,61,243,244,84,67,26,185,103,37,27,78,175,1,48,118,246,180,
254,231,151,241,193,47,102,237,198,187,14,126,239,161,98,66,36,199,104,165,238,161,153,132,
184,199,143,52,33,33,104,185,1,216,148,236,80,212,211,229,233,50,33,33,86,234,233,74,
80,214,216,149,51,112,229,254,59,123,67,114,229,111,151,206,191,244,207,167,143,29,115,131,
164,226,85,164,17,74,51,28,134,151,118,241,215,128,207,134,224,191,33,127,212,158,93,139,
140,154,19,255,88,223,56,61,135,204,61,224,156,101,192,155,43,114,122,208,1,56,139,49,
121,233,60,186,89,135,243,242,24,228,105,232,103,169,217,123,112,123,16,237,185,115,218,119,
220,122,215,133,210,232,153,164,153,223,200,115,174,53,168,79,112,30,78,104,177,185,85,216,
7,162,135,168,169,249,10,9,42,75,217,103,147,6,144,10,68,242,173,168,217,29,216,0,
95,189,153,202,46,252,250,201,63,255,248,216,3,191,126,253,245,179,195,86,169,235,240,17,
47,83,135,178,166,177,211,28,106,122,195,101,112,28,218,116,25,90,225,50,99,182,28,230,
106,98,107,173,104,213,191,163,168,205,115,67,158,118,242,213,140,39,253,92,83,215,30,209,
150,130,201,63,48,59,122,126,148,244,20,241,196,80,60,75,66,82,52,72,168,10,26,8,
6,191,158,108,226,138,139,7,157,11,80,185,63,89,79,14,48,50,241,236,243,95,254,2,
104,236,12,175,90,234,168,207,179,231,204,152,121,0,85,10,109,176,2,146,25,188,31,236,
154,210,38,229,62,74,248,97,121,186,169,18,35,119,231,53,135,110,101,180,54,212,58,53,
80,235,68,209,197,88,125,93,4,55,119,252,89,33,79,113,226,73,105,20,34,208,217,52,
186,200,99,137,21,124,4,132,129,122,136,179,8,171,136,194,85,253,198,236,181,141,221,159,
39,226,17,156,71,124,109,207,51,47,124,171,171,102,67,171,131,207,245,92,176,22,195,13,
215,210,77,79,129,70,6,53,140,132,54,33,226,53,29,245,149,119,11,5,232,253,124,119,
60,149,231,155,245,81,44,84,209,158,3,118,164,153,101,93,136,186,76,240,192,19,66,211,
85,68,155,43,151,39,8,238,4,186,92,70,233,102,169,221,187,229,109,73,168,216,89,241,
69,69,73,221,254,144,171,50,14,206,32,92,107,63,76,235,142,37,77,145,3,185,184,202,
33,86,121,66,8,81,132,211,254,76,102,66,60,49,192,230,133,99,51,104,114,75,15,81,
234,206,79,122,213,190,123,139,117,155,119,213,178,167,225,219,27,62,161,34,177,212,122,102,
68,128,66,205,1,19,237,254,222,12,226,44,17,12,232,67,190,33,79,64,188,55,58,223,
210,219,133,16,239,251,19,189,70,144,124,182,39,104,175,151,142,91,125,166,86,146,178,7,
69,102,58,124,248,67,5,70,127,32,172,117,138,80,81,176,41,162,255,146,52,184,37,201,
7,171,41,221,35,1,154,158,193,137,83,61,244,82,211,3,244,146,43,28,168,182,217,118,
110,199,63,24,36,59,70,71,43,232,146,152,216,78,218,196,232,44,144,117,240,40,236,169,
3,136,202,189,77,157,20,233,130,80,224,173,14,223,10,164,72,26,104,11,165,184,206,190,
81,40,81,243,238,163,167,98,89,67,119,138,43,143,193,137,3,156,43,233,236,150,146,0,
176,154,145,70,185,92,217,26,22,142,43,42,213,15,152,231,138,38,245,49,128,43,93,136,
206,213,170,194,16,29,195,72,111,84,211,10,156,253,232,99,236,14,241,55,186,199,176,146,
36,234,164,106,23,192,253,88,232,83,227,90,198,95,151,73,53,227,102,230,128,170,19,153,
162,147,101,166,101,98,127,129,136,3,215,51,151,217,68,171,50,222,117,1,223,48,18,241,
210,218,185,217,186,158,105,244,78,158,58,229,206,189,197,28,124,20,10,126,163,125,140,127,
46,86,21,241,30,129,143,128,239,77,177,183,230,3,226,104,74,2,135,192,220,69,241,176,
248,1,79,64,145,240,186,108,70,20,62,113,232,83,29,151,42,235,94,241,181,75,186,113,
137,94,66,80,229,194,16,89,146,53,206,87,6,0,171,28,0,172,18,158,152,114,143,223,
80,251,244,135,118,122,218,224,161,236,178,239,40,199,164,24,61,133,171,134,0,67,105,186,
144,152,33,223,210,86,73,188,48,137,54,26,59,101,244,45,204,31,204,184,77,47,179,10,
209,125,49,179,64,207,172,68,72,218,103,145,251,190,24,73,220,3,1,22,46,157,194,39,
37,214,203,16,108,15,124,114,7,62,192,122,193,143,21,88,9,95,57,133,56,169,5,145,
89,103,114,75,58,136,142,212,246,152,89,26,158,50,9,171,114,125,182,118,87,226,232,157,
71,147,8,171,25,73,77,230,124,184,238,11,51,62,163,199,138,124,14,164,229,90,82,115,
145,82,183,130,240,147,129,81,163,73,28,150,51,225,85,112,153,187,99,164,68,149,77,237,
194,79,15,187,12,42,180,119,204,232,210,166,185,126,209,129,240,124,236,171,155,62,187,78,
218,79,49,186,169,220,5,211,152,93,48,193,218,213,125,122,218,126,234,200,157,93,136,78,
187,146,132,254,181,27,227,25,99,179,75,115,109,180,172,254,15,230,30,204,93,207,143,28,
71,21,158,110,166,186,67,183,90,86,247,206,236,236,216,51,113,20,225,224,216,71,130,56,
129,44,28,16,130,139,189,178,98,103,133,144,55,193,70,44,137,173,117,236,92,32,241,70,
16,132,34,136,29,131,35,197,202,97,35,57,139,119,195,127,16,164,252,1,28,184,231,144,
191,133,247,179,234,85,117,175,19,223,104,185,188,243,107,103,187,95,85,87,189,122,239,251,
190,183,51,164,106,137,66,26,77,104,187,131,178,158,94,198,83,146,97,44,225,89,75,27,
250,157,182,87,122,57,86,237,92,27,248,157,23,99,153,206,166,217,29,176,206,117,246,102,
130,206,166,86,226,66,21,77,216,61,79,195,148,23,142,227,32,139,140,203,10,170,40,162,
240,224,234,84,85,55,81,79,115,121,204,42,214,172,193,155,103,158,26,248,195,32,192,57,
133,207,174,178,36,165,17,224,180,127,8,212,35,159,54,109,232,51,246,125,252,252,232,228,
208,247,88,249,203,229,154,87,215,147,139,29,254,219,120,110,65,188,114,52,96,8,163,37,
121,156,150,94,16,145,132,75,90,93,138,150,228,67,29,199,168,80,168,21,104,198,162,220,
232,229,26,229,151,143,45,103,107,171,96,148,85,120,8,8,8,17,1,140,149,27,49,100,
92,48,254,182,171,10,17,210,83,2,33,6,62,208,89,245,69,208,166,244,154,92,106,248,
54,149,214,84,17,83,149,103,5,144,133,31,33,247,239,79,38,125,17,69,3,133,105,84,
68,177,1,185,152,134,36,99,0,73,87,34,46,156,100,247,164,246,57,58,223,60,213,128,
74,208,164,132,29,126,150,23,184,100,23,228,94,47,22,32,224,0,58,182,11,28,132,117,
213,120,48,89,81,116,82,138,152,85,161,155,198,156,245,10,93,148,17,165,92,25,16,67,
125,78,149,117,21,165,10,199,175,94,126,57,146,140,38,251,241,233,135,203,72,72,153,90,
144,151,16,233,46,231,138,79,16,190,46,9,107,208,104,61,150,138,163,162,88,125,43,135,
21,222,225,19,56,243,2,5,187,80,70,206,97,99,136,92,65,185,52,152,206,200,83,192,
205,34,149,39,101,214,48,106,64,34,112,17,204,211,97,173,25,139,5,238,204,101,237,147,
104,137,140,174,63,163,111,144,170,117,219,11,107,240,194,74,183,34,50,80,116,9,228,247,
162,52,14,72,128,80,103,53,24,243,109,42,173,43,163,116,79,240,47,26,116,80,192,81,
0,133,51,140,208,128,95,223,116,174,32,87,158,180,203,168,216,66,168,177,64,218,1,28,
203,132,113,3,82,244,160,143,87,99,111,163,14,26,124,35,92,240,184,70,168,243,98,134,
109,186,186,0,209,155,83,186,86,6,68,22,72,103,135,68,114,92,112,36,0,212,89,251,
88,91,124,203,84,142,26,118,30,244,85,206,168,113,244,27,65,198,147,138,55,149,206,2,
113,11,50,2,36,34,41,156,136,177,196,121,205,110,25,215,42,168,145,37,222,116,228,249,
54,139,26,84,173,96,113,4,77,65,82,13,130,86,225,25,45,38,141,87,114,35,185,103,
66,183,64,15,47,208,144,147,73,61,6,157,146,26,84,127,90,184,235,33,89,6,50,171,
48,109,54,96,134,102,209,199,123,63,31,188,46,111,21,144,47,35,158,33,55,49,75,48,
1,174,59,177,64,133,3,254,37,116,121,70,97,57,39,149,36,109,117,9,44,75,92,58,
226,202,59,126,191,168,188,156,24,54,13,173,170,48,18,132,225,48,240,140,242,96,11,28,
248,112,31,59,184,42,183,128,225,128,218,118,174,32,225,196,174,18,241,186,22,7,1,248,
166,218,252,126,97,52,6,221,245,49,70,92,23,13,235,35,29,199,6,230,88,69,40,29,
78,48,48,209,244,236,114,82,239,109,99,22,178,74,52,64,204,74,12,40,204,232,230,70,
70,204,8,53,8,92,132,223,8,129,75,46,227,149,59,95,58,207,209,166,222,39,157,201,
39,134,81,3,175,151,138,189,65,51,161,52,7,86,234,70,183,137,99,209,96,14,145,97,
175,217,175,134,77,63,5,57,117,135,43,114,27,56,5,160,117,112,135,208,161,87,48,231,
109,22,254,87,163,24,219,241,86,172,163,199,164,157,79,39,237,108,186,0,11,137,58,71,
44,45,204,134,121,96,173,244,238,187,239,38,74,172,17,115,94,78,105,202,173,153,210,200,
178,68,94,176,89,149,143,134,194,190,142,235,62,96,25,105,143,223,160,67,83,161,138,130,
20,154,23,13,94,196,1,224,148,56,97,166,108,35,155,167,66,117,76,40,195,38,39,39,
243,118,202,117,66,65,221,14,39,2,106,56,197,128,169,58,214,174,91,160,60,16,122,41,
240,15,158,61,77,138,64,56,160,64,172,115,138,22,155,12,200,109,137,217,14,98,179,37,
180,234,38,1,4,211,104,179,109,101,37,203,84,169,175,202,7,245,148,92,110,74,39,39,
172,130,30,109,95,234,191,56,170,62,72,228,171,138,208,64,186,223,70,163,70,130,22,197,
16,29,143,246,134,212,82,65,11,95,17,189,97,149,91,180,28,13,76,156,189,26,172,204,
68,18,75,82,2,13,26,88,14,165,161,241,231,100,222,167,167,156,224,29,192,193,193,126,
176,226,191,30,125,241,5,104,47,182,113,242,17,173,227,66,45,85,83,15,48,162,15,197,
210,31,213,97,228,16,226,142,101,60,207,195,52,6,235,157,236,145,137,54,59,72,250,102,
139,28,29,7,154,108,123,52,80,190,143,248,94,134,222,63,162,197,163,121,56,20,236,25,
5,64,35,188,34,150,9,109,117,208,51,217,57,216,55,150,121,253,206,45,20,165,12,55,
101,93,219,193,197,141,69,34,112,238,34,217,33,209,75,113,129,241,105,101,81,66,205,242,
97,42,3,74,222,97,16,6,141,5,184,70,108,86,31,37,27,180,19,154,69,91,196,134,
167,131,5,31,144,9,127,132,154,148,6,240,92,40,42,168,215,54,33,73,141,55,224,132,
91,59,57,236,70,220,57,72,102,249,94,41,239,116,254,138,51,221,60,109,85,57,75,103,
230,49,79,54,42,87,127,200,79,17,96,82,137,239,30,17,9,107,201,194,40,3,31,3,
135,156,251,58,43,166,76,237,62,75,219,155,85,95,42,96,128,66,171,29,144,105,37,150,
90,55,78,51,217,170,60,19,164,180,167,65,204,177,63,254,182,216,163,216,178,86,221,188,
161,163,47,114,176,218,102,152,206,60,192,49,5,206,86,78,197,93,152,106,5,91,120,157,
212,248,22,174,202,65,30,114,58,195,197,150,205,69,194,219,49,23,62,226,27,31,98,211,
35,106,215,190,97,195,129,164,228,26,109,57,150,224,106,195,9,174,40,165,211,136,239,162,
126,22,217,115,210,121,241,63,107,83,124,34,5,197,54,236,132,247,254,229,203,183,110,93,
186,116,41,213,62,227,241,232,70,43,16,33,42,67,232,34,87,133,1,231,88,192,210,114,
185,135,168,73,93,176,150,179,150,203,68,212,207,97,84,91,249,178,98,59,92,188,201,8,
236,222,211,237,132,82,97,65,58,204,71,218,125,192,35,224,153,210,40,8,55,180,71,227,
91,204,151,197,198,241,137,253,141,131,3,143,47,29,157,63,127,241,226,69,75,156,145,189,
44,114,178,70,40,24,178,146,29,26,227,9,2,34,169,174,109,121,40,233,189,139,85,162,
244,112,145,138,14,70,15,193,147,7,73,208,154,180,113,51,216,165,21,38,85,25,151,78,
233,116,6,170,155,104,226,182,116,218,24,15,219,99,132,18,145,5,246,0,208,30,67,98,
247,220,227,147,188,168,62,248,240,192,163,55,71,103,223,92,63,31,205,133,173,206,130,209,
210,33,55,234,20,111,214,60,114,225,6,112,177,9,224,153,232,104,89,104,17,13,183,244,
68,166,178,210,87,226,123,28,37,85,97,123,15,211,103,35,51,168,158,44,189,238,11,130,
97,130,131,13,22,34,110,49,55,187,246,74,119,129,111,42,94,108,171,196,18,228,41,160,
45,89,106,11,2,80,211,181,53,43,251,195,52,217,169,126,98,138,79,78,201,46,235,189,
45,207,91,24,93,244,183,129,73,235,38,133,11,172,211,220,166,149,203,153,245,53,93,9,
79,171,108,138,46,33,172,218,85,22,112,102,26,14,206,67,145,249,44,100,143,132,163,202,
124,65,95,168,57,147,232,187,146,5,71,204,210,170,74,83,179,180,10,101,202,34,221,168,
64,82,173,18,159,179,9,220,51,156,179,5,178,203,50,133,37,165,255,26,84,46,175,171,
8,240,24,242,85,141,5,238,212,129,117,218,98,222,170,37,242,31,116,70,71,44,173,65,
226,103,244,170,178,84,215,132,161,122,149,234,186,224,194,117,224,75,10,253,236,246,229,51,
55,35,102,232,128,190,177,112,69,176,10,121,70,46,64,198,163,56,83,56,96,40,121,39,
16,12,44,17,207,101,226,201,49,74,99,203,89,168,236,24,102,33,249,206,64,82,215,142,
224,175,151,41,70,167,118,198,123,200,178,232,83,234,170,83,156,16,140,74,141,245,59,221,
108,22,154,228,45,4,71,16,240,192,206,226,82,235,36,143,232,167,239,66,100,138,184,159,
102,107,84,89,155,233,82,82,148,124,128,153,249,24,166,166,125,141,122,231,225,22,70,45,
54,188,135,187,141,24,243,120,159,105,227,137,9,78,74,251,77,25,187,88,131,187,170,100,
230,241,115,183,139,133,162,100,42,82,250,119,78,203,159,86,53,103,53,129,220,172,30,35,
181,176,134,0,52,91,162,115,162,73,111,225,141,151,91,42,152,71,41,68,224,210,184,231,
34,90,6,213,10,151,196,74,30,189,207,9,224,92,186,209,229,202,226,112,146,50,215,44,
55,49,183,133,146,5,253,212,204,158,244,160,218,187,15,231,23,214,247,66,191,220,121,205,
189,177,190,126,226,71,219,219,87,175,38,184,195,73,95,59,143,232,172,51,109,218,47,190,
127,82,175,142,92,226,156,69,140,242,152,44,195,2,74,61,188,77,102,113,253,89,0,227,
58,131,233,244,176,132,156,98,201,69,163,227,189,21,101,57,108,53,215,182,246,71,247,13,
236,115,143,182,27,71,31,100,159,236,249,229,245,237,27,171,47,92,222,137,69,48,200,18,
108,133,186,197,150,16,11,149,130,193,116,53,5,179,207,226,18,235,152,50,193,170,219,14,
155,42,150,231,74,59,243,12,96,217,10,123,246,2,67,21,14,203,121,101,66,6,22,165,
22,191,128,24,162,96,97,199,169,101,117,38,108,49,114,124,5,176,81,43,141,135,102,137,
46,38,211,114,233,113,255,146,178,199,122,207,143,249,95,225,135,150,134,244,136,180,110,142,
30,60,122,101,215,39,33,46,255,242,194,205,219,49,213,32,229,33,209,166,188,51,173,253,
250,78,230,234,224,66,37,156,105,128,1,205,61,165,116,133,130,143,180,22,123,54,42,176,
101,212,178,216,236,52,148,117,52,123,249,8,99,119,243,230,176,192,182,97,171,4,106,174,
161,155,28,66,59,193,86,240,12,82,71,176,5,101,188,214,212,176,171,2,1,232,155,29,
241,135,31,193,125,112,238,193,214,252,228,195,93,159,71,121,253,183,255,221,190,214,190,117,
229,10,197,184,163,58,2,9,23,55,224,206,104,137,126,210,251,17,184,212,5,244,21,180,
174,192,95,177,140,99,242,214,17,226,33,91,157,82,220,34,203,196,243,2,31,218,3,158,
63,31,197,225,82,196,95,161,70,102,120,193,0,57,93,9,30,136,49,43,170,41,252,152,
21,205,252,216,147,30,152,234,61,183,113,116,244,240,147,79,182,114,111,220,191,223,217,126,
241,244,233,211,22,201,231,9,88,166,125,173,237,186,78,200,83,100,235,174,20,67,25,124,
68,143,86,97,16,76,201,155,17,137,86,140,97,157,12,88,163,16,90,14,60,163,122,118,
12,126,218,203,156,11,249,72,159,241,17,63,143,236,66,76,181,187,200,84,59,181,247,210,
222,167,159,18,241,1,115,180,63,188,112,225,23,155,183,255,51,125,227,99,155,193,35,151,
98,134,116,180,25,81,209,152,142,22,40,165,150,76,166,124,35,251,220,147,143,44,39,73,
126,207,144,147,42,105,37,96,235,157,133,116,229,65,172,77,29,247,136,94,150,165,52,196,
152,191,18,160,143,190,70,122,10,141,183,42,10,78,134,164,45,50,13,254,54,91,157,138,
148,215,93,68,175,242,22,14,79,150,243,96,251,99,132,46,247,102,167,79,192,67,164,17,
4,133,229,114,7,122,227,204,253,234,210,221,173,143,100,105,28,143,63,254,248,175,127,89,
191,240,220,7,55,190,124,117,59,74,42,48,37,108,166,252,161,182,155,247,14,176,97,62,
55,205,170,71,120,1,178,1,134,79,143,119,153,98,160,237,192,53,228,104,198,121,4,118,
187,218,105,192,94,75,105,115,91,80,120,158,84,23,78,171,13,39,56,254,229,51,104,164,
11,63,223,56,122,176,143,243,230,83,152,65,61,247,217,63,183,55,127,243,206,59,111,190,
185,237,161,186,154,200,48,166,98,78,71,149,219,150,242,101,82,211,28,70,165,242,66,4,
209,29,109,168,80,49,32,43,215,173,167,253,170,204,210,105,2,142,63,22,32,74,99,177,
112,29,0,81,84,243,46,159,244,16,18,62,38,57,240,219,219,19,104,206,115,123,213,249,
15,247,54,116,25,218,220,188,254,187,27,175,110,174,95,251,224,198,87,95,221,152,164,213,
5,22,129,184,54,177,22,237,234,188,99,68,158,69,142,69,254,124,140,166,10,196,178,212,
191,143,173,45,235,70,15,204,233,193,155,141,141,98,32,188,79,91,247,13,44,130,11,241,
232,238,123,207,222,223,191,207,250,109,48,31,174,223,185,115,231,253,207,63,95,251,18,142,
214,48,52,5,176,204,68,6,79,102,176,44,162,166,181,12,34,97,162,72,9,40,32,207,
48,107,136,64,12,68,252,2,58,88,31,90,156,155,255,157,235,145,229,134,9,41,1,34,
56,204,10,50,38,229,61,145,142,184,78,89,22,210,20,234,170,201,80,178,207,163,141,245,
159,236,110,78,125,88,123,115,253,236,43,155,183,127,250,111,56,2,233,113,136,145,48,73,
73,87,109,43,12,157,214,51,117,60,245,114,46,76,157,136,81,68,100,43,126,5,198,61,
242,175,58,46,170,5,255,144,198,162,22,192,172,113,227,250,44,144,204,16,54,4,27,236,
175,157,238,56,141,143,113,155,255,3,175,119,103,235,202,59,251,87,66,181,231,63,124,239,
222,189,123,127,187,125,251,7,59,109,36,143,213,18,119,133,155,112,87,248,122,2,209,8,
79,118,22,166,48,224,92,0,158,218,149,240,160,92,206,43,23,11,80,5,166,158,167,102,
68,220,148,210,201,178,231,239,141,190,27,27,46,45,39,100,37,96,154,145,52,209,241,45,
113,151,19,252,87,119,14,158,247,151,247,251,151,175,125,38,19,38,1,218,176,159,16,193,
10,103,95,233,232,40,13,23,161,138,25,133,114,136,182,11,135,184,60,245,169,28,198,207,
247,189,238,64,35,142,120,168,170,189,162,220,154,32,89,96,193,70,16,8,91,198,60,193,
93,130,158,93,222,218,253,117,229,129,138,47,252,248,237,183,38,17,179,140,157,105,79,206,
133,199,2,177,95,34,176,25,18,194,93,32,203,64,131,7,85,217,103,16,68,188,13,91,
97,65,44,80,246,88,128,17,49,160,48,37,127,92,109,215,210,218,99,211,177,252,229,188,
81,30,70,199,60,12,252,199,104,201,221,221,51,239,125,251,79,122,157,231,190,251,138,38,
82,53,217,0,148,170,210,220,232,75,223,105,114,121,122,154,49,35,104,96,93,12,212,167,
136,118,154,74,225,120,40,61,180,22,254,94,27,48,147,104,247,5,247,201,221,151,62,252,
8,208,243,210,65,175,157,253,254,250,250,217,107,215,55,125,120,88,2,214,100,251,37,241,
105,160,205,139,199,176,37,117,196,80,180,41,108,238,105,92,21,74,160,51,161,31,202,52,
203,95,66,116,18,156,240,92,167,34,56,245,57,24,174,241,0,118,213,125,89,30,143,249,
0,114,49,123,123,91,89,133,26,174,180,221,88,93,191,121,179,137,23,115,132,178,227,13,
53,211,201,64,175,3,253,144,153,139,185,243,177,40,81,110,231,113,79,62,75,182,20,69,
102,2,221,200,131,182,123,98,39,145,161,32,7,58,26,227,244,151,195,72,111,4,193,31,
33,246,123,128,253,68,224,71,231,217,176,40,149,99,133,101,231,59,62,139,114,253,186,5,
236,99,182,113,9,224,175,142,183,244,84,39,214,68,90,60,118,95,31,32,194,128,29,252,
210,141,97,254,7,124,91,39,131,175,132,105,117,73,188,6,12,235,116,193,93,132,205,121,
228,75,98,201,208,14,146,240,75,64,110,44,59,228,86,32,64,191,241,0,253,34,1,232,
43,52,236,212,179,33,254,99,240,248,25,139,139,177,84,248,33,201,232,250,113,117,30,40,
105,56,10,18,24,169,32,117,88,165,45,193,48,60,167,24,69,17,3,240,1,87,127,196,
2,238,245,26,190,147,63,227,49,184,127,212,25,74,131,173,120,1,16,11,29,179,96,97,
89,2,146,163,193,116,4,86,68,194,143,0,216,37,31,23,161,174,24,62,103,239,49,0,
230,35,199,37,79,1,241,89,4,136,23,215,179,80,174,38,170,65,21,102,12,201,121,62,
99,81,195,150,44,87,198,4,68,186,146,209,255,227,97,32,236,223,10,7,60,30,141,254,
7,183,23,204,157,221,110,220,198,21,199,201,193,14,233,146,32,140,165,62,182,171,93,73,
189,169,209,234,17,154,27,167,129,115,209,171,64,113,140,52,87,82,35,27,176,16,116,33,
69,189,50,106,41,74,83,180,128,212,200,65,107,160,134,21,184,70,101,68,122,130,182,121,
131,62,64,129,190,77,207,231,204,153,209,42,200,101,23,30,41,90,111,44,14,57,28,206,
156,243,59,255,255,247,125,221,154,71,184,103,53,137,223,251,112,220,60,214,124,117,66,172,
249,26,179,230,35,200,162,129,4,197,2,97,217,192,143,207,195,178,215,153,248,90,103,60,
123,109,13,120,106,68,205,17,253,158,208,255,243,147,27,49,242,85,109,138,135,143,136,133,
7,68,124,78,25,193,15,13,70,190,124,35,70,190,62,178,248,121,241,211,57,37,10,252,
151,19,104,204,154,139,92,100,120,205,253,135,87,145,53,135,54,66,214,124,121,33,136,249,
236,198,207,156,109,174,153,215,202,202,218,138,166,129,1,118,69,26,177,101,146,156,40,188,
190,51,80,7,166,237,44,228,129,16,96,7,153,99,61,11,127,143,121,252,226,55,191,27,
230,44,56,6,13,152,184,109,68,202,27,50,139,0,75,179,130,119,137,107,56,100,213,107,
88,155,150,174,155,226,198,100,74,129,194,65,53,164,121,29,117,202,98,120,137,142,168,199,
163,98,217,192,232,134,187,176,220,47,44,45,7,16,250,42,252,103,241,232,81,230,28,218,
44,112,82,212,19,13,12,180,107,77,203,82,88,144,147,8,81,219,113,222,172,19,177,7,
168,75,43,33,186,231,80,201,195,87,176,25,170,250,78,115,234,157,234,60,211,178,28,156,
153,105,49,90,49,195,16,183,244,42,112,140,208,8,108,183,138,64,56,199,106,128,71,115,
121,115,154,105,26,74,6,52,100,69,205,167,146,14,180,21,62,155,149,241,218,78,233,228,
14,116,246,7,80,216,2,59,219,2,0,220,182,172,252,116,0,71,14,199,89,7,163,94,
117,84,148,208,3,98,167,68,86,66,63,6,24,31,129,55,129,241,171,186,69,196,180,1,
232,29,16,202,49,50,214,164,183,66,173,64,236,196,103,7,150,140,192,85,174,152,179,19,
142,225,9,178,96,228,26,243,155,248,205,32,86,45,54,88,205,116,220,122,36,224,233,81,
216,74,199,134,244,28,170,60,204,234,30,168,70,120,188,86,72,91,119,210,168,103,64,93,
211,170,24,97,243,69,164,89,8,66,159,174,67,57,221,250,128,252,135,219,22,216,197,86,
48,227,78,193,115,68,139,17,215,11,163,218,244,234,252,128,45,193,49,247,162,42,247,4,
50,105,202,160,68,204,176,100,21,124,74,37,107,111,212,74,22,183,84,29,55,34,167,87,
185,234,144,32,84,162,166,97,137,48,109,93,221,19,65,14,215,86,32,152,78,194,234,67,
214,38,41,240,26,11,52,13,150,226,93,15,109,138,69,127,162,85,177,184,206,109,10,40,
48,67,135,208,61,184,37,151,127,20,64,214,216,171,131,12,138,158,227,177,235,16,80,160,
120,122,80,116,8,96,52,229,64,75,10,83,170,113,155,179,208,52,174,238,26,156,89,26,
39,149,109,216,241,86,60,11,241,249,205,231,162,245,109,165,202,18,56,19,181,29,221,104,
109,84,117,150,155,136,224,164,150,168,144,30,139,188,177,182,23,234,25,135,235,99,245,210,
101,38,90,218,218,116,216,143,0,40,148,6,39,66,32,194,55,246,36,236,31,196,106,226,
156,129,14,244,192,130,240,207,150,129,54,103,169,70,178,183,168,175,59,166,250,16,123,148,
120,89,205,58,247,78,165,235,112,224,203,94,4,225,102,26,192,184,188,192,249,68,61,29,
188,6,217,184,86,68,119,255,67,205,220,231,106,215,164,127,34,115,2,126,8,207,204,98,
194,64,7,254,89,40,94,56,59,196,63,195,80,129,27,128,111,235,163,23,187,151,227,112,
150,94,254,246,224,243,207,115,41,26,133,192,217,242,210,205,145,60,12,242,19,178,18,178,
64,95,109,37,219,49,26,84,34,252,3,247,20,157,40,92,40,50,255,221,6,120,57,98,
202,140,42,147,189,82,200,43,117,228,82,137,95,90,186,103,216,164,6,59,69,29,156,234,
61,112,244,120,197,92,254,7,240,178,36,23,126,91,96,46,167,20,95,66,103,77,10,174,
121,14,82,65,137,227,212,54,145,159,240,69,202,68,10,93,104,27,168,24,23,189,192,114,
14,35,57,123,251,182,48,196,61,2,197,183,135,234,53,204,64,177,218,164,209,5,31,208,
196,214,225,176,134,132,54,144,135,99,122,160,240,227,254,236,151,203,23,177,95,159,254,236,
193,251,7,7,116,209,226,200,198,111,117,76,164,123,231,242,46,177,81,22,60,116,56,79,
15,220,11,219,90,17,196,219,209,177,26,83,3,49,6,234,88,107,119,145,39,170,197,222,
32,167,195,94,54,154,207,31,92,198,231,241,206,151,255,62,56,120,246,236,120,39,240,185,
194,232,178,123,82,109,60,192,210,179,157,64,184,76,55,22,194,220,150,8,24,4,94,86,
28,233,86,2,227,222,34,55,75,123,98,188,153,188,236,21,185,148,64,145,195,110,200,34,
16,175,158,191,184,248,40,174,200,246,30,62,124,248,232,254,253,224,159,34,163,131,142,211,
71,239,19,5,209,83,199,167,100,204,123,163,245,93,35,137,201,173,28,136,29,217,109,222,
105,117,204,2,19,147,26,137,51,142,130,167,1,11,109,226,47,150,120,43,200,99,236,221,
199,87,143,67,95,78,63,216,217,217,57,59,67,1,91,180,96,171,203,136,78,226,147,56,
88,184,40,42,46,41,31,13,70,54,120,67,100,150,43,184,67,31,4,132,20,143,31,198,
11,28,247,32,76,166,137,3,65,40,229,176,5,106,6,164,236,153,131,92,94,210,134,168,
35,31,252,31,170,171,221,141,176,45,216,63,22,183,221,2,151,187,180,15,51,92,34,35,
199,77,60,219,53,81,159,181,192,177,50,208,105,53,26,214,31,56,111,65,5,87,137,74,
163,72,41,210,62,213,105,121,14,199,219,98,17,100,219,103,112,103,86,148,155,54,121,145,
129,12,62,109,173,189,7,225,156,75,9,223,73,47,238,231,243,203,139,72,184,21,31,108,
238,236,188,29,11,112,28,194,177,8,43,213,69,168,232,42,125,138,91,70,0,71,11,71,
226,15,202,200,118,17,104,39,212,149,177,61,125,191,75,24,203,214,6,233,58,171,254,209,
165,142,19,173,237,188,161,98,59,133,92,59,42,138,192,139,156,2,154,199,242,252,185,218,
136,29,255,248,99,75,96,98,75,124,67,130,174,190,90,58,0,218,42,30,90,77,102,93,
100,178,180,62,100,103,11,172,118,227,56,3,146,89,6,240,210,232,252,60,211,217,0,246,
213,169,62,184,241,245,48,88,172,136,157,234,207,194,154,211,157,92,71,211,244,16,196,106,
83,224,171,141,165,170,28,155,67,182,26,131,200,186,206,182,68,37,114,123,178,193,184,184,
122,17,207,226,87,239,239,195,169,1,246,113,193,45,45,121,4,80,229,1,237,235,16,76,
117,244,32,43,27,82,229,160,224,61,75,150,135,82,124,11,93,23,165,2,162,33,232,33,
211,156,208,119,141,139,161,118,174,32,172,99,128,217,224,142,33,211,237,131,230,159,72,73,
132,248,73,85,107,60,47,234,96,59,111,69,23,57,175,43,127,160,209,130,50,153,38,25,
112,12,13,78,33,207,248,43,80,62,24,55,203,247,78,141,32,60,146,162,190,137,70,172,
100,68,101,34,72,212,83,95,91,43,35,207,134,10,86,196,64,180,208,244,125,237,180,146,
66,180,151,16,163,5,154,135,26,1,190,116,164,146,55,87,36,20,93,208,30,14,127,207,
202,209,242,1,141,13,42,58,172,192,134,142,252,40,36,203,153,53,23,19,228,33,171,139,
131,14,43,21,81,191,72,215,190,60,224,134,221,93,60,234,173,141,226,163,141,43,243,160,
220,59,60,129,209,69,50,191,8,0,46,69,221,79,235,197,76,251,126,109,57,185,150,250,
20,40,74,101,12,199,12,187,19,109,47,108,226,186,176,119,185,147,92,117,140,246,59,126,
250,107,94,6,111,35,243,20,109,21,106,131,149,11,13,17,10,139,189,106,190,248,249,229,
101,120,244,156,236,255,122,247,79,52,126,90,108,66,253,129,130,56,240,100,216,106,104,190,
73,61,137,180,28,141,202,87,196,235,74,19,124,133,218,118,148,198,80,178,200,116,196,19,
185,189,210,25,60,34,197,79,205,205,225,109,254,137,246,86,124,109,27,226,75,57,126,66,
187,4,252,65,57,172,30,112,157,174,159,76,164,227,151,127,126,243,42,116,252,206,157,59,
159,12,163,14,63,107,241,195,29,78,2,219,11,30,250,221,240,173,29,215,202,9,68,231,
88,146,165,48,45,112,89,69,98,79,145,233,232,23,243,116,214,141,170,82,162,203,156,64,
113,9,169,229,120,200,215,21,167,28,105,112,212,28,237,105,157,20,228,194,101,157,192,101,
157,116,75,147,9,158,11,153,31,54,238,155,243,240,233,127,222,122,242,68,232,193,192,174,
241,196,231,43,224,212,42,224,212,170,44,239,31,22,81,94,90,110,197,145,88,138,150,166,
211,69,62,4,108,166,197,168,168,102,30,14,185,62,177,167,9,17,32,89,200,158,64,10,
125,212,103,124,31,45,212,65,226,227,195,207,206,194,217,223,124,231,157,127,228,242,164,36,
192,109,94,226,31,160,84,104,99,6,118,64,24,141,39,146,75,13,24,224,7,216,204,3,
48,54,129,179,54,134,188,206,228,61,250,205,175,127,245,250,226,155,56,181,108,62,221,62,
183,216,21,200,74,251,76,181,59,17,60,44,231,63,240,231,213,185,184,36,57,125,13,195,
178,70,54,215,4,133,195,201,118,126,142,56,90,170,25,3,147,5,34,89,17,203,226,136,
123,243,225,206,85,236,232,249,249,246,215,93,92,97,209,170,19,17,179,28,143,74,46,61,
111,229,110,212,80,213,254,235,92,97,113,210,82,92,94,172,100,110,148,124,50,50,123,86,
122,172,77,189,157,64,162,113,108,27,103,212,126,127,52,254,235,95,88,75,28,134,244,246,
217,108,239,203,175,103,155,255,221,123,58,158,67,123,105,71,124,166,245,108,210,184,97,130,
51,51,32,71,156,212,18,65,46,3,30,66,135,77,112,35,22,30,122,125,236,159,63,139,
227,105,118,122,122,126,126,110,14,3,206,240,40,85,136,246,22,119,20,123,158,60,107,235,
50,121,84,151,43,163,138,45,135,36,203,21,104,208,70,242,62,103,191,24,222,187,248,27,
9,104,210,161,157,236,205,102,167,255,252,246,219,127,89,249,209,8,165,40,250,220,13,51,
138,14,243,136,21,244,162,130,200,98,59,38,172,169,78,18,81,70,88,75,238,11,121,246,
107,197,65,90,200,215,170,128,159,182,160,141,187,206,218,184,52,126,191,89,57,254,226,106,
27,22,56,124,213,183,182,246,110,109,63,205,61,254,12,47,35,25,207,132,55,81,101,91,
14,138,246,130,30,145,62,49,255,145,88,61,177,50,157,191,65,26,53,121,87,97,5,151,
74,129,103,114,99,97,28,37,19,5,107,58,148,2,85,99,139,188,86,75,188,141,89,113,
82,4,68,146,45,63,190,123,17,243,91,71,251,91,179,211,147,151,47,79,141,92,59,117,
118,20,104,33,254,25,112,170,26,198,31,145,53,112,2,18,46,67,22,191,134,112,168,197,
199,60,97,115,101,9,87,137,8,0,75,212,29,99,148,75,84,45,55,159,30,194,47,86,
56,134,82,205,161,236,11,190,244,17,164,176,64,5,173,216,67,1,217,28,245,207,186,246,
169,144,176,187,89,49,180,14,144,93,64,4,178,171,82,41,160,225,173,56,237,117,195,34,
217,14,101,59,108,142,90,190,183,251,234,34,118,123,107,235,240,206,214,232,101,106,97,176,
56,204,133,119,235,121,194,200,113,49,127,163,86,242,181,183,37,37,95,93,59,244,42,209,
134,55,55,25,45,193,36,241,189,245,238,238,15,98,192,245,112,54,59,17,246,34,220,40,
74,191,64,214,195,179,60,171,238,142,152,191,186,166,202,29,106,104,34,88,103,155,55,208,
149,231,197,48,9,167,146,242,110,207,178,130,48,146,239,253,241,162,209,233,169,112,79,102,
95,29,126,34,88,75,147,200,29,95,83,201,119,177,86,69,165,134,101,206,49,78,9,61,
98,75,149,132,185,122,209,98,164,220,200,106,170,63,108,240,149,117,62,150,187,111,32,52,
226,138,45,97,113,102,59,44,21,236,252,24,126,245,106,99,85,61,41,117,51,95,218,55,
81,70,254,14,179,14,239,171,210,20,36,161,211,140,93,77,244,142,189,244,164,17,9,130,
69,73,30,105,182,105,6,171,168,78,36,202,233,183,145,86,145,60,58,6,62,92,20,62,
74,180,36,43,76,136,245,165,69,81,156,126,150,68,116,202,12,69,193,14,14,64,213,105,
224,199,171,131,138,81,20,28,52,44,15,143,18,155,88,121,216,135,137,184,207,80,148,85,
152,81,64,170,82,48,20,91,93,79,113,85,12,249,37,218,146,150,184,137,104,74,113,148,
214,41,165,230,43,74,81,216,207,192,63,156,144,27,197,255,249,107,158,182,96,155,233,6,
254,15,157,7,236,221,223,107,218,80,20,7,112,59,166,236,7,133,174,140,129,131,149,49,
176,149,238,105,93,95,11,174,97,27,236,201,213,178,129,15,118,81,234,166,196,72,210,189,
77,151,180,208,129,67,220,216,214,130,125,89,25,26,26,41,236,95,156,109,110,238,143,147,
104,122,155,88,13,211,103,45,247,92,110,140,122,190,253,28,63,73,138,187,129,38,41,134,
171,125,3,146,20,15,152,36,5,68,251,92,224,193,13,135,218,55,231,124,146,230,158,149,
96,153,190,72,220,229,133,138,3,230,115,251,75,0,226,179,183,35,221,163,82,23,2,19,
142,88,176,195,17,151,135,246,236,211,240,139,252,15,121,68,88,29,55,148,23,193,98,28,
249,77,112,117,210,153,59,180,206,20,179,232,196,164,27,118,36,28,65,86,157,128,100,93,
216,137,58,124,200,233,34,27,97,23,230,30,218,23,9,85,85,227,127,3,228,172,210,83,
71,204,38,200,83,47,142,245,226,110,216,178,89,151,236,210,150,36,65,16,110,220,0,92,
208,192,155,117,133,164,178,203,38,41,187,146,147,43,188,156,27,55,215,54,98,158,13,37,
41,122,241,3,170,46,169,255,168,65,143,109,212,254,154,95,63,109,14,85,146,165,14,166,
86,149,164,71,210,85,27,104,65,27,102,214,217,59,46,150,141,34,174,236,183,44,203,185,
207,65,168,100,62,21,178,65,234,216,133,148,49,168,138,217,9,14,211,36,173,73,113,101,
165,86,121,194,107,134,77,154,9,134,2,29,55,205,114,2,127,59,169,164,183,114,105,23,
243,139,49,190,28,166,215,168,13,47,119,147,11,27,92,214,210,179,135,6,117,151,108,213,
165,114,197,11,217,130,136,150,39,154,5,223,51,198,140,104,237,161,248,242,17,149,209,168,
65,36,139,137,104,220,153,159,34,88,30,8,150,245,125,189,220,247,188,201,166,214,155,85,
191,100,213,164,19,85,188,36,149,117,3,88,238,208,145,13,77,153,2,81,195,129,40,253,
60,178,17,143,24,139,100,215,126,54,155,138,250,173,224,105,57,121,216,77,51,46,51,147,
29,99,58,135,216,78,188,150,19,202,38,52,158,25,37,124,251,80,118,222,228,55,238,65,
139,41,40,91,105,160,165,196,116,149,168,225,89,3,108,37,56,182,18,218,74,208,82,66,
149,246,78,182,73,250,224,163,166,56,165,163,112,73,70,126,229,34,235,195,237,114,252,67,
151,12,50,145,181,151,213,157,100,50,108,78,208,249,199,217,212,173,200,201,30,25,246,162,
65,239,231,34,126,143,235,112,242,161,158,15,105,140,242,122,62,223,237,140,134,217,193,139,
94,91,171,139,80,226,9,72,202,129,7,138,67,206,137,14,28,231,125,25,73,199,142,108,
116,138,36,178,145,47,20,254,46,66,242,134,151,180,185,198,244,170,153,225,187,238,196,141,
23,105,195,82,3,179,144,184,177,186,245,175,244,251,189,30,206,104,104,130,88,205,243,97,
51,163,199,101,156,111,152,124,216,12,74,127,172,199,14,255,144,203,171,31,130,23,252,26,
48,206,86,107,176,6,140,149,13,249,58,191,127,240,3,55,151,222,231,117,85,204,8,130,
151,231,50,2,191,133,241,90,160,199,66,215,117,86,26,244,89,224,84,229,148,149,28,89,
127,222,37,201,17,77,204,100,50,75,9,225,244,180,61,105,188,202,109,122,214,37,142,123,
100,19,186,73,154,112,237,232,91,229,169,170,102,248,45,149,96,237,20,148,254,40,238,158,
89,41,168,217,182,212,106,169,98,216,113,20,148,47,42,191,43,197,113,97,143,149,252,174,
168,232,186,24,180,120,226,76,161,1,241,4,8,39,40,110,114,188,95,34,221,190,215,202,
194,230,166,211,48,25,110,150,128,217,171,14,179,4,14,99,5,67,233,102,161,97,130,90,
192,47,190,180,99,184,67,45,42,66,161,144,188,114,160,4,0,36,104,101,134,65,37,56,
212,237,79,97,227,70,168,4,71,148,36,56,174,51,9,14,101,220,122,136,215,56,80,119,
77,196,37,178,49,227,21,217,136,133,62,178,1,71,61,254,3,176,30,212,93,93,139,28,
105,21,158,46,186,170,180,138,34,246,59,93,211,105,51,147,160,40,236,230,78,241,7,196,
11,47,133,33,89,133,29,63,118,102,113,3,134,221,12,217,220,4,150,100,162,16,136,49,
14,9,152,92,12,174,100,131,9,147,86,175,20,22,212,59,133,224,189,130,249,55,190,231,
243,61,231,173,154,221,224,157,77,78,79,170,123,62,186,206,251,125,206,115,158,231,36,105,
71,43,239,248,57,210,142,92,150,75,210,142,104,221,73,210,142,179,44,34,233,165,29,223,
24,135,133,24,101,199,89,206,75,223,142,41,61,238,201,55,12,149,30,145,81,163,191,48,
130,255,120,184,177,46,32,145,30,64,31,11,47,237,184,62,42,237,184,183,165,252,28,103,
62,67,218,17,112,30,36,217,120,238,4,105,71,225,235,16,92,200,24,218,228,63,30,52,
114,230,244,137,90,142,12,23,121,13,45,199,45,252,163,17,55,130,220,26,185,150,163,73,
174,236,95,100,12,201,57,43,230,184,229,196,28,207,156,57,61,42,230,200,64,19,250,18,
11,215,128,51,32,238,66,32,122,76,132,28,20,67,167,159,140,193,104,34,228,8,86,246,
16,8,38,228,195,108,191,48,130,16,223,218,152,127,121,168,222,72,25,127,65,96,16,40,
133,205,212,181,67,37,112,12,157,227,124,139,36,30,24,255,131,13,146,228,127,64,158,182,
163,252,235,60,16,150,67,206,172,179,77,162,102,3,200,236,186,148,14,194,138,69,76,29,
235,27,128,251,128,91,97,135,108,208,235,73,131,242,45,163,107,177,177,81,217,74,75,6,
225,88,245,5,56,37,175,91,163,232,59,110,110,106,40,53,131,104,15,103,111,10,44,114,
174,75,45,166,130,247,36,180,65,114,211,113,81,139,121,130,181,248,20,223,135,50,168,10,
202,205,229,47,193,241,150,8,66,232,181,20,45,151,239,128,20,122,15,173,18,75,235,1,
218,178,92,200,109,61,90,37,72,80,156,108,91,145,219,86,216,191,148,124,75,38,43,191,
45,164,211,40,26,89,7,185,168,174,6,164,142,238,123,106,36,9,129,42,214,152,25,142,
1,106,20,204,157,66,82,24,238,18,161,16,83,184,225,105,7,49,161,9,111,55,226,241,
160,196,91,195,136,20,149,21,227,142,151,63,79,152,9,65,34,229,206,99,14,117,26,107,
238,23,192,104,2,91,54,0,97,228,114,47,162,229,248,194,220,118,57,172,154,245,124,139,
179,25,66,130,212,70,7,76,26,57,5,177,115,96,6,1,254,53,133,232,40,115,62,207,
156,169,107,14,11,119,53,117,97,24,96,128,14,90,139,171,120,68,202,68,154,147,184,160,
163,238,246,20,240,51,83,200,1,109,178,210,124,5,0,140,77,0,97,64,209,84,76,181,
144,181,148,134,37,122,69,42,209,175,40,115,214,50,34,37,210,194,32,10,41,126,7,140,
143,57,66,155,24,222,180,72,210,142,219,43,227,164,131,139,23,62,207,45,137,251,134,203,
210,107,74,183,79,36,221,142,248,109,2,213,112,33,112,73,93,191,86,173,105,167,152,131,
233,36,49,196,225,40,22,31,143,88,145,175,100,73,232,136,121,188,143,0,174,136,168,161,
58,126,169,97,19,4,210,46,141,18,204,40,79,117,220,44,77,39,81,233,60,50,182,68,
87,180,145,80,38,2,12,144,137,101,142,160,138,205,115,108,11,113,11,219,215,20,94,148,
220,242,42,6,121,233,246,133,98,160,55,196,62,136,178,104,198,74,197,44,45,73,45,57,
13,234,246,141,230,49,100,227,88,50,3,1,21,109,54,212,91,144,199,5,126,86,112,73,
152,111,107,17,124,53,11,116,137,83,92,244,8,150,250,130,63,232,52,105,32,17,96,176,
255,2,108,22,109,216,195,180,154,159,171,2,1,146,54,229,201,152,184,67,120,119,120,72,
61,179,110,217,216,240,245,231,157,79,133,211,163,55,22,6,217,241,73,2,48,13,35,186,
46,248,233,74,140,204,185,168,168,82,29,115,43,161,29,81,29,145,177,7,180,109,48,54,
234,68,210,86,82,228,87,50,69,130,152,215,9,72,168,138,186,196,112,128,211,173,180,2,
218,156,65,43,104,220,177,236,99,201,99,77,108,204,139,63,222,145,200,101,154,150,102,222,
112,173,75,198,248,15,230,64,201,60,54,25,176,86,215,38,41,192,55,15,251,229,70,210,
140,184,216,219,84,111,75,215,157,100,172,90,94,105,0,26,6,111,27,209,201,46,149,102,
73,79,132,188,125,42,28,2,118,145,129,138,135,103,45,104,129,67,101,134,242,206,100,224,
184,232,78,152,181,150,115,22,22,93,12,166,247,11,206,139,59,59,103,189,46,111,39,205,
214,25,117,0,231,84,166,90,193,136,124,145,58,92,57,209,32,92,130,106,156,240,72,4,
229,94,220,75,202,142,49,183,3,9,79,200,96,65,31,179,194,124,208,227,156,98,230,136,
46,164,123,100,128,170,142,40,104,90,185,75,5,177,116,178,199,154,187,110,211,27,140,107,
175,11,192,133,23,207,143,146,27,175,239,254,112,118,54,23,152,202,155,79,65,187,176,2,
214,116,68,155,164,17,90,11,170,204,56,105,8,48,56,89,135,15,235,181,225,73,185,1,
166,159,249,104,5,152,229,84,12,141,241,189,116,132,111,154,25,29,52,117,22,166,249,198,
28,21,116,238,187,176,122,244,60,57,234,236,222,143,254,241,247,17,25,72,61,78,13,5,
41,16,28,212,240,130,129,92,40,69,174,38,167,139,128,80,209,200,32,213,36,178,235,97,
28,148,192,97,95,22,163,154,132,167,50,169,71,235,23,43,160,73,12,54,167,200,65,4,
2,195,217,16,249,142,12,221,75,176,250,39,33,91,59,119,152,77,211,110,55,255,122,112,
112,255,110,231,165,225,186,153,57,47,118,51,149,135,51,123,43,128,132,23,68,22,147,209,
26,76,28,68,71,82,162,153,227,220,56,28,233,110,209,89,218,203,106,2,35,77,24,243,
7,108,159,175,225,200,76,51,51,123,33,174,193,167,56,98,211,177,154,99,197,228,69,149,
193,132,202,57,66,157,24,200,190,206,242,210,223,51,142,188,120,112,237,234,149,127,123,129,
147,89,206,159,86,10,3,73,173,235,129,39,43,16,164,176,4,163,53,189,44,153,199,108,
123,86,231,131,148,79,49,233,52,227,240,104,147,49,213,86,244,90,123,106,204,115,48,145,
81,151,155,201,114,192,112,219,148,111,233,124,176,209,109,79,131,120,12,173,23,101,238,149,
243,220,254,225,199,207,93,124,162,203,156,56,192,237,65,15,44,16,53,171,197,108,42,3,
133,172,24,117,42,134,198,121,170,112,187,189,137,71,13,193,19,49,76,25,186,35,67,211,
192,35,187,32,36,25,205,152,210,70,37,247,84,75,127,4,111,185,117,163,130,67,22,158,
181,18,53,78,107,132,235,21,10,100,232,144,6,82,145,132,185,18,179,199,41,21,126,140,
216,171,43,171,29,61,32,127,247,171,103,91,131,107,179,2,73,157,119,107,131,161,6,226,
117,42,160,215,8,187,141,41,118,230,160,191,174,183,13,67,101,44,19,90,233,55,213,9,
133,165,204,6,232,94,68,98,149,107,9,102,164,80,163,12,90,233,174,60,77,81,211,24,
169,103,251,51,85,93,167,239,133,253,39,109,159,200,42,139,122,179,16,183,4,92,236,92,
251,68,79,39,11,170,3,249,139,213,99,237,190,63,191,113,99,64,242,100,231,143,140,131,
203,40,65,70,32,77,52,216,103,155,109,202,232,42,92,91,74,204,198,35,212,36,101,67,
155,33,169,238,103,18,145,76,255,43,17,103,20,130,252,34,118,98,65,127,21,204,98,118,
242,131,33,50,205,144,215,72,119,172,249,164,68,59,86,74,4,84,141,65,117,73,13,111,
231,145,135,93,2,197,225,62,190,19,165,199,192,118,133,166,223,71,43,195,131,181,119,120,
243,47,47,63,117,82,143,179,206,169,28,12,105,17,157,132,32,214,105,245,24,115,163,193,
176,222,156,172,172,235,247,69,132,22,35,30,27,77,63,24,130,11,211,18,228,249,34,225,
238,20,28,84,78,152,222,142,207,161,181,215,84,224,167,148,125,166,249,205,32,204,176,138,
51,49,126,148,70,183,77,89,64,42,3,69,28,228,206,57,231,198,23,173,212,77,88,98,
7,136,41,6,51,40,172,48,39,216,155,84,104,190,189,58,90,105,45,221,223,174,222,250,
253,42,223,179,218,48,29,106,57,202,144,136,94,239,215,155,186,177,219,247,193,44,160,240,
196,82,14,233,165,155,121,10,135,59,98,6,160,66,97,74,28,224,51,117,254,19,97,90,
18,184,140,56,92,83,110,37,6,4,82,209,186,197,152,72,118,214,167,6,133,113,165,172,
202,50,163,93,177,205,98,113,0,134,152,71,16,179,178,42,132,32,208,189,64,205,64,56,
209,30,113,162,164,30,120,218,24,122,255,248,252,241,195,213,101,109,136,223,238,127,252,231,
28,16,111,219,160,235,82,21,140,190,213,9,92,144,172,231,129,33,150,55,14,197,147,106,
201,28,143,42,14,101,204,11,107,52,64,104,144,120,229,66,203,255,227,105,160,134,184,66,
83,178,93,142,162,123,134,217,232,34,203,102,154,170,125,105,195,182,26,106,66,180,38,175,
41,161,6,1,77,203,20,37,3,69,218,163,103,141,199,79,112,157,62,255,54,104,72,202,
205,28,238,223,185,115,231,157,119,158,206,243,182,81,191,207,128,83,42,83,145,84,54,50,
24,55,97,29,112,28,50,54,40,75,111,233,231,124,5,190,135,230,42,195,194,0,184,195,
208,87,49,161,31,18,231,219,201,171,24,207,21,91,198,24,203,212,224,36,24,82,158,57,
81,21,233,100,101,88,102,108,255,167,181,153,220,17,208,22,139,99,210,59,248,254,239,158,
62,80,223,190,122,245,106,239,234,7,246,92,227,122,185,4,74,162,119,29,131,21,55,24,
153,247,116,31,19,48,144,131,9,180,29,140,189,221,145,23,149,158,204,200,139,77,136,47,
178,183,133,23,3,138,238,99,51,2,97,210,26,3,143,39,6,111,105,189,159,65,14,39,
35,184,211,1,56,204,32,227,50,24,42,162,198,28,122,44,73,127,50,68,181,205,244,63,
99,240,186,33,99,182,167,222,24,168,45,61,89,237,244,167,143,31,104,194,230,240,234,141,
27,119,111,93,228,77,253,60,229,104,50,209,236,24,53,105,147,117,86,169,143,16,143,105,
16,44,96,172,5,109,142,58,64,128,181,86,74,212,255,229,209,160,197,118,168,161,29,72,
162,53,226,104,67,1,52,86,74,101,53,34,64,119,2,144,146,40,248,76,31,175,148,149,
165,32,246,139,194,83,45,85,14,244,141,31,41,168,129,167,251,197,153,248,153,206,200,132,
146,107,115,62,193,65,176,92,59,126,250,73,18,169,189,255,114,54,51,249,96,140,194,59,
225,249,14,92,137,182,64,3,158,190,42,206,39,21,125,109,154,204,73,3,0,158,241,30,
4,186,129,179,60,0,29,134,242,130,245,101,17,189,88,32,47,92,227,59,172,21,155,76,
174,40,139,81,180,163,71,227,148,195,14,237,55,62,70,242,166,168,82,77,82,149,220,157,
84,177,19,102,13,38,118,170,161,198,123,137,150,84,123,105,190,49,232,99,35,71,185,90,
189,247,248,177,202,81,94,189,191,247,207,131,143,62,218,230,61,169,22,66,206,65,136,50,
210,50,161,161,24,37,174,223,189,136,81,98,254,41,16,89,34,94,52,114,130,33,186,80,
218,174,145,159,155,174,95,180,208,85,3,12,15,35,86,201,94,71,106,182,184,179,137,20,
40,144,31,44,234,228,113,71,183,145,67,106,11,55,131,56,62,148,34,99,89,27,193,249,
91,184,84,113,194,26,91,90,130,152,4,165,170,44,232,91,41,41,75,175,41,35,173,198,
59,43,110,163,10,189,22,184,173,112,136,44,193,84,172,178,78,98,149,183,87,205,91,187,
207,159,171,88,229,193,193,193,175,174,253,242,230,77,47,40,140,66,149,203,185,177,101,44,
125,32,146,20,146,254,68,198,3,149,1,93,46,195,34,211,177,244,45,210,47,69,223,185,
135,31,140,237,219,195,48,193,88,126,69,97,134,4,102,42,61,140,185,20,56,173,5,60,
229,80,231,177,129,160,204,109,35,144,89,59,38,160,112,73,126,215,20,66,71,9,124,27,
11,234,155,200,193,79,9,64,251,88,176,143,197,24,133,185,37,246,37,212,221,187,119,244,
230,10,133,65,191,0,227,226,55,63,184,249,141,15,68,206,50,9,48,98,231,239,151,61,
66,84,23,11,242,79,71,254,141,142,198,65,17,255,223,135,110,145,88,68,185,40,60,116,
165,97,191,172,179,13,122,54,185,140,32,149,71,47,134,228,126,131,122,29,83,221,33,8,
230,116,8,41,139,36,80,62,192,243,9,48,214,108,43,171,100,213,84,26,64,12,156,31,
103,176,134,190,14,218,1,60,22,27,128,58,96,192,134,72,141,0,70,205,159,36,51,115,
38,165,243,19,92,56,154,135,87,30,233,186,113,112,240,224,43,47,255,245,77,81,91,144,
186,98,163,140,152,246,81,41,187,216,113,191,87,217,84,28,148,1,62,220,2,146,199,29,
98,142,37,155,12,32,228,130,56,172,90,54,131,187,214,18,133,1,155,161,69,64,102,188,
123,14,216,105,78,199,233,247,248,84,156,86,163,240,75,224,126,52,18,216,168,60,180,22,
10,172,128,241,164,129,152,59,226,27,242,134,8,172,43,204,18,193,42,21,43,184,213,95,
163,171,239,133,71,143,143,86,130,248,219,126,119,111,127,255,224,217,238,238,213,109,15,221,
158,9,169,95,144,217,4,83,240,11,188,70,147,13,177,16,228,129,11,35,166,24,209,175,
203,78,123,173,89,74,61,162,52,209,156,153,227,80,198,10,230,128,240,131,77,83,219,122,
242,246,106,106,139,152,179,35,46,115,156,37,62,143,32,3,94,92,102,9,12,69,218,244,
120,231,225,119,158,60,213,104,207,238,31,63,125,188,127,109,79,250,37,247,204,185,207,40,
186,114,94,122,153,213,76,231,67,213,78,195,58,104,175,67,176,175,56,13,96,124,187,46,
35,189,98,36,206,106,106,184,200,208,208,10,23,80,152,129,73,142,143,86,0,164,90,92,
218,156,153,138,27,112,89,69,106,137,209,109,132,31,167,222,150,62,160,23,25,222,218,66,
84,218,133,23,151,127,246,226,153,30,171,191,125,120,248,238,165,75,81,29,87,118,222,169,
100,192,56,10,121,4,182,162,163,192,88,19,116,107,17,113,184,203,206,17,188,241,13,55,
67,65,215,186,180,92,233,3,58,198,28,215,94,150,46,81,158,31,233,133,154,174,74,150,
194,35,128,39,139,48,127,71,32,201,229,18,107,63,121,219,106,132,222,250,195,123,31,126,
184,231,197,93,53,64,171,49,92,226,140,19,252,120,157,51,28,230,66,152,197,73,106,211,
137,136,217,156,179,11,4,186,187,42,255,4,46,165,232,49,42,157,26,225,223,93,82,1,
253,233,246,241,23,21,159,122,251,214,251,7,183,31,92,178,101,97,240,127,43,252,89,69,
66,58,164,144,140,247,64,106,129,91,33,125,120,201,158,107,168,145,153,153,79,130,114,24,
230,215,202,212,51,51,236,29,48,221,173,8,123,46,73,216,51,36,97,207,237,219,247,154,
187,74,220,127,56,235,114,93,207,45,90,166,176,98,163,195,6,192,21,65,79,79,118,74,
74,133,131,90,8,145,129,228,71,198,149,171,38,16,60,124,72,78,14,44,73,138,122,138,
179,249,108,68,231,243,201,149,203,71,73,231,243,79,135,215,81,129,64,86,110,28,178,203,
8,228,217,4,166,165,104,155,192,183,130,18,139,233,81,112,141,54,68,126,167,107,150,141,
144,138,75,75,211,141,214,108,137,81,42,57,114,116,178,153,76,50,14,18,91,187,226,116,
59,43,213,97,221,148,162,0,163,17,138,64,246,46,147,205,76,66,202,86,35,52,102,64,
86,73,35,244,253,206,207,255,85,252,61,145,22,48,116,178,228,137,92,100,36,157,138,175,
119,214,31,140,111,159,136,54,14,137,228,240,221,77,99,202,109,218,2,29,161,38,242,202,
5,40,175,233,132,0,241,18,122,159,32,154,117,3,127,81,175,227,238,16,254,190,192,189,
32,175,28,239,51,171,33,68,120,103,197,78,132,98,153,41,246,156,216,53,2,3,252,193,
107,203,96,100,202,45,224,127,40,48,234,67,62,169,26,70,231,64,86,83,90,29,25,125,
209,235,6,96,206,67,162,139,206,2,178,166,42,145,71,166,2,1,161,118,108,17,151,24,
99,67,157,41,143,130,240,177,93,6,80,93,204,60,66,182,78,240,18,215,110,25,173,113,
6,248,99,139,180,107,34,55,26,84,110,180,125,61,185,81,213,27,173,205,8,117,204,186,
118,3,54,66,200,43,29,222,46,161,105,52,36,63,235,193,208,133,19,233,236,168,175,77,
6,114,163,243,49,185,209,55,140,220,168,36,94,146,218,168,74,87,213,165,66,38,109,126,
204,231,207,88,176,194,95,83,41,154,91,62,76,193,93,166,62,90,140,169,143,150,73,125,
180,124,13,245,209,122,168,62,90,255,95,170,143,130,0,233,218,127,1,219,47,204,93,223,
139,100,199,117,238,123,153,186,149,220,203,245,168,127,206,244,184,71,107,66,4,150,30,242,
20,2,1,5,86,132,4,2,33,177,229,216,15,194,144,172,9,134,157,88,90,164,68,49,
248,193,187,228,197,73,72,214,15,201,10,108,178,196,36,214,70,211,206,131,255,1,131,94,
99,63,228,33,38,32,242,224,127,37,231,87,85,157,83,85,183,167,103,215,96,151,84,187,
115,187,123,123,186,111,213,169,58,117,206,119,190,175,214,190,95,121,236,1,160,102,86,88,
117,33,26,217,243,80,157,49,74,223,87,171,52,164,9,55,112,46,87,90,162,229,80,121,
50,85,100,236,235,21,25,23,210,147,102,183,236,216,242,150,54,8,138,106,150,16,108,30,
69,91,243,181,67,159,243,66,40,42,225,125,240,67,135,71,146,107,199,5,29,137,45,224,
51,170,170,225,98,167,105,46,153,4,244,82,72,61,239,220,217,72,1,8,148,108,108,240,
185,101,134,16,77,20,156,233,91,255,241,189,79,135,2,15,22,85,61,151,215,47,150,156,
50,237,150,164,186,4,222,201,0,38,235,132,114,26,96,239,45,201,112,13,73,207,147,170,
1,80,208,112,22,44,51,102,221,127,92,169,148,192,50,9,98,167,70,254,64,50,7,88,
192,58,132,17,246,29,155,83,147,188,7,36,199,192,95,134,82,229,76,73,201,185,102,242,
39,145,55,19,111,63,210,252,64,222,101,16,218,58,41,172,160,63,98,33,201,71,137,114,
228,199,89,73,202,121,118,187,80,88,181,237,67,225,44,65,161,250,72,239,131,100,196,146,
61,163,149,37,158,23,58,242,165,59,4,29,7,0,108,4,194,10,245,7,252,79,12,6,
200,36,128,220,228,88,123,135,29,33,55,148,170,29,89,24,104,179,49,10,83,155,217,175,
198,47,17,167,216,211,84,50,131,195,135,197,45,75,206,137,51,19,37,125,122,74,187,122,
150,132,99,110,136,42,247,131,120,108,244,101,152,92,170,69,73,213,113,142,202,156,164,208,
9,232,213,1,158,24,177,195,43,230,3,23,14,54,45,201,111,12,204,65,111,202,31,8,
112,186,66,230,57,84,231,4,128,184,250,18,113,22,126,129,104,104,67,77,15,224,124,225,
179,187,37,220,216,37,107,217,181,94,48,121,6,16,100,62,116,171,43,239,113,99,105,92,
44,79,29,136,46,19,190,215,192,210,33,30,216,76,219,6,183,106,56,159,161,52,142,11,
31,30,123,131,26,27,156,242,88,141,34,226,9,40,90,40,1,217,109,3,60,121,35,128,
70,196,187,95,66,199,26,164,189,250,82,31,245,104,173,119,76,13,210,165,170,65,58,207,
235,33,192,212,236,21,112,163,198,11,64,162,225,189,200,167,167,243,124,111,156,107,45,152,
71,197,24,227,81,1,123,20,194,38,174,202,78,60,205,224,118,226,131,172,173,226,156,200,
9,48,59,146,228,78,27,86,25,162,77,155,147,169,115,97,62,25,233,133,1,182,141,55,
11,239,24,200,31,195,88,2,151,234,110,189,102,8,188,105,203,244,19,45,5,125,184,12,
80,141,80,102,21,18,214,129,10,23,233,113,177,191,122,130,97,97,150,68,165,191,192,38,
190,250,149,92,35,57,148,116,225,106,121,241,242,229,86,110,222,50,44,64,98,204,84,35,
229,165,31,204,128,123,214,251,12,151,97,132,168,138,7,222,39,19,22,77,107,73,24,180,
20,249,108,68,10,195,105,62,157,4,41,9,69,206,9,90,142,61,128,115,32,159,208,81,
158,39,242,238,227,223,20,54,28,88,80,163,37,240,165,160,118,58,134,14,2,115,95,151,
60,87,64,165,14,34,156,24,193,60,0,30,95,32,145,172,176,46,142,56,108,112,179,55,
144,181,88,6,66,226,114,8,233,10,113,105,125,24,205,10,236,198,112,119,25,48,146,215,
96,164,165,249,231,240,198,231,52,234,203,205,121,207,181,101,143,104,245,219,19,175,233,247,
240,143,176,253,71,24,34,236,170,188,249,115,212,147,234,227,160,100,71,58,173,138,136,122,
192,31,150,28,196,63,0,120,152,162,31,81,162,39,46,233,30,144,107,231,251,165,192,242,
232,209,48,9,28,206,19,124,50,66,190,185,99,200,9,183,16,100,94,244,194,28,221,180,
73,29,201,42,197,232,57,194,71,109,73,162,198,236,123,72,35,12,162,12,210,10,24,183,
2,192,13,208,248,81,227,72,113,156,69,53,116,78,248,219,40,63,74,180,149,81,242,49,
64,141,112,92,240,15,246,211,198,98,223,170,88,62,82,90,195,92,57,8,213,210,52,95,
57,215,91,189,126,192,249,28,208,70,182,185,76,191,244,28,251,171,116,38,110,145,245,21,
167,207,53,174,217,239,223,187,23,38,79,138,159,67,193,222,42,245,124,201,102,195,239,217,
143,145,211,66,31,118,219,195,40,154,140,131,69,129,50,84,20,193,7,205,184,12,121,17,
52,69,104,74,209,84,195,210,65,231,242,13,130,249,168,61,245,13,49,109,59,18,6,12,
36,0,141,214,166,74,36,96,169,248,140,107,214,99,201,134,62,61,195,116,59,193,130,139,
238,228,248,198,52,154,167,167,97,41,42,26,46,73,48,129,9,239,125,42,44,30,73,168,
118,96,114,196,212,150,113,105,130,169,7,249,215,114,154,241,20,155,158,101,85,220,102,182,
92,77,35,43,53,198,50,48,213,105,172,124,79,92,238,244,235,169,35,242,110,35,29,27,
45,95,48,1,177,104,112,207,63,206,238,189,162,43,29,50,248,35,47,104,106,70,66,77,
138,120,211,226,81,227,106,162,80,166,189,15,106,51,122,9,57,102,70,102,144,171,9,106,
153,41,186,9,115,69,238,11,149,184,246,188,188,115,27,41,93,56,246,197,172,37,215,15,
54,214,150,83,224,9,157,153,205,216,228,237,72,18,145,56,96,13,220,150,198,166,107,79,
16,242,221,50,214,123,166,103,100,115,228,196,213,11,102,57,109,187,225,2,166,45,244,1,
75,61,138,166,49,153,244,67,191,196,160,53,254,128,93,173,136,217,134,154,173,159,202,77,
138,110,17,176,139,211,198,43,2,141,174,191,117,243,169,208,234,0,132,88,187,36,138,142,
51,160,139,109,209,209,18,55,106,220,180,169,191,74,72,247,61,22,131,239,247,143,120,197,
253,237,123,175,56,27,211,199,237,27,14,251,210,177,76,13,87,213,101,248,124,33,82,195,
174,110,148,234,106,51,148,84,13,52,213,30,53,73,235,15,155,90,63,249,126,194,66,202,
227,55,24,174,218,165,222,183,108,105,38,86,65,40,188,113,172,91,87,176,154,72,162,46,
21,206,241,155,199,129,104,245,88,16,93,176,64,253,120,53,231,40,25,69,204,102,39,183,
110,113,117,22,134,110,216,251,7,96,22,25,46,164,171,61,127,28,74,189,228,145,231,115,
90,161,209,11,160,14,51,88,214,102,100,78,224,165,47,254,16,46,248,201,52,213,151,252,
207,1,110,177,188,193,65,56,2,243,125,179,13,28,88,230,211,74,175,235,62,157,101,120,
175,125,14,116,88,131,45,108,206,197,233,216,247,123,101,7,127,205,11,186,86,183,90,172,
117,87,167,21,62,81,200,162,78,198,177,236,123,21,38,116,82,36,105,157,9,151,161,33,
242,37,189,158,180,48,201,50,167,153,225,130,87,34,151,158,227,34,106,235,224,197,161,149,
90,176,164,82,157,116,188,195,133,167,120,10,126,167,126,25,158,179,70,195,174,155,250,250,
124,177,153,36,19,216,168,147,22,145,187,31,218,229,90,197,188,171,42,101,202,9,144,42,
125,93,56,181,81,247,76,47,27,89,121,145,141,65,109,44,179,230,56,171,11,238,16,118,
54,182,145,251,105,205,200,116,89,115,229,113,138,32,157,111,240,156,134,23,98,84,203,115,
0,130,35,141,232,134,20,125,211,247,141,227,146,77,94,125,86,83,3,167,170,74,139,210,
145,9,143,42,130,206,19,119,243,228,38,227,157,221,114,10,128,136,247,125,81,195,153,142,
214,232,11,110,112,57,73,46,150,108,62,169,69,163,155,215,140,110,69,221,132,0,151,125,
177,14,27,165,61,161,7,78,153,241,182,202,13,124,196,117,107,211,9,7,92,181,80,81,
40,12,7,189,250,88,116,58,156,152,201,106,135,215,227,233,227,241,20,207,18,240,30,218,
156,122,109,112,98,126,242,220,166,176,196,120,41,218,4,88,209,188,116,55,159,121,252,65,
3,172,4,13,92,27,230,136,103,146,241,25,171,81,243,153,27,249,81,228,60,67,155,106,
170,246,59,57,105,39,171,42,245,185,68,142,191,88,225,60,101,125,26,180,146,55,161,155,
71,3,228,0,74,104,231,40,211,181,52,27,29,16,182,144,227,199,162,65,52,3,122,187,
40,245,149,155,145,220,182,170,223,214,87,53,72,138,250,156,218,1,200,251,35,206,62,230,
252,147,237,138,174,82,214,95,108,195,241,76,132,103,164,115,117,38,194,118,149,27,45,68,
247,158,102,121,156,149,146,131,12,77,12,120,78,58,84,178,67,170,99,81,250,114,75,145,
185,200,108,122,90,22,178,174,27,121,172,145,183,37,0,186,26,103,114,90,36,92,132,61,
201,208,165,212,44,198,0,157,215,174,187,143,228,232,166,250,140,98,33,202,182,168,200,36,
193,42,151,28,143,218,208,41,11,118,46,73,152,108,112,88,48,130,141,155,231,166,103,4,
242,172,105,106,54,28,221,213,202,160,155,73,23,207,214,206,235,51,182,79,85,72,82,82,
154,98,61,236,217,80,160,154,199,44,148,239,242,66,235,187,80,34,77,201,33,120,132,141,
119,60,61,145,226,240,211,241,182,45,183,101,64,174,142,190,29,33,51,51,118,1,137,109,
75,5,154,204,119,111,29,231,89,148,225,166,157,138,197,197,213,49,170,159,100,192,232,106,
203,223,180,171,235,53,87,134,63,232,202,218,249,238,11,148,151,121,113,94,212,23,194,93,
146,172,56,39,183,54,236,182,87,28,146,45,140,214,162,81,203,182,208,93,222,158,221,219,
254,200,53,200,29,90,159,210,183,179,70,30,179,255,78,103,72,42,250,208,10,130,218,182,
57,3,128,214,71,143,201,1,112,196,27,164,239,106,93,33,117,210,167,79,43,94,49,171,
63,133,128,116,235,44,244,181,41,74,186,178,70,101,146,173,244,38,135,151,231,99,236,39,
118,146,62,113,174,152,218,192,34,126,127,211,177,75,222,210,73,237,61,99,77,48,56,77,
84,74,36,6,22,25,129,2,43,208,209,246,57,84,156,97,8,117,67,111,165,187,66,88,
61,174,25,72,63,26,130,195,230,100,221,107,139,224,210,224,24,209,227,116,89,23,43,148,
122,122,128,190,142,46,239,158,58,103,218,114,100,127,155,22,6,77,201,58,151,203,68,254,
43,151,102,87,93,110,108,180,81,34,142,214,72,225,0,115,132,141,106,237,229,149,88,127,
60,150,134,229,33,68,196,143,143,155,86,151,191,202,217,219,26,173,129,244,136,92,140,51,
222,120,77,2,190,234,79,147,221,250,184,201,82,222,219,219,128,88,252,62,113,165,177,69,
148,108,164,177,183,141,174,225,143,213,251,154,171,58,195,103,91,70,134,242,54,244,113,203,
212,134,26,201,46,34,47,92,159,182,154,233,109,66,41,46,77,199,71,6,162,128,27,123,
73,52,26,169,168,64,135,97,193,111,99,22,238,12,184,12,105,206,197,186,9,6,124,181,
177,10,156,7,50,196,134,89,195,203,107,43,141,182,128,85,151,177,52,198,86,0,114,89,
73,119,171,152,103,121,212,61,98,207,204,103,111,239,181,34,209,212,13,101,195,224,180,181,
196,130,178,44,0,162,6,82,155,69,155,140,229,222,201,2,231,21,191,23,108,82,109,205,
148,16,200,200,54,204,113,190,198,6,49,113,230,202,214,245,242,253,210,13,112,58,86,150,
6,55,197,106,173,134,64,161,228,29,147,155,13,57,191,76,137,41,60,11,173,182,62,243,
123,162,58,79,112,12,57,129,111,74,222,114,168,162,28,161,117,37,167,43,71,184,47,142,
159,209,143,75,139,66,31,12,180,183,231,166,218,196,42,195,38,105,27,138,214,25,94,43,
248,223,176,247,40,73,170,161,172,224,24,186,65,151,94,231,79,210,131,8,217,16,150,249,
60,46,104,32,34,113,157,149,91,155,74,209,40,199,28,240,35,135,230,251,237,243,15,189,
58,41,220,124,250,52,60,63,249,169,82,59,168,18,146,216,36,155,211,251,224,35,27,21,
154,197,58,30,161,232,10,117,42,83,251,98,216,108,159,227,43,235,205,187,240,220,43,235,
82,240,93,147,77,121,91,220,150,87,199,185,136,21,104,172,102,135,41,222,101,27,8,38,
162,105,105,154,84,121,212,250,16,56,110,74,70,196,12,218,110,52,14,116,144,44,4,239,
180,93,201,86,229,125,182,209,190,112,211,190,128,118,165,196,150,152,175,241,230,210,242,2,
42,222,21,208,113,58,158,58,121,199,137,80,65,44,204,87,153,115,232,78,62,9,253,8,
246,228,186,60,154,211,103,20,66,55,36,173,125,177,213,27,229,82,223,215,87,246,122,19,
80,19,237,89,24,160,161,253,74,27,144,28,248,30,89,87,114,246,152,179,68,82,230,195,
18,225,169,224,80,152,171,87,171,68,170,30,220,86,5,124,83,123,230,178,186,89,223,100,
84,134,73,210,231,28,52,214,215,10,139,96,210,223,115,6,205,99,15,20,122,143,170,212,
98,71,205,232,70,241,212,164,116,122,83,98,137,10,201,45,37,108,82,112,118,52,178,81,
233,4,108,205,135,182,243,104,42,68,104,171,189,130,149,164,56,64,169,19,162,57,63,124,
162,121,61,166,37,205,11,23,174,35,153,134,15,8,249,96,68,190,212,252,168,43,150,164,
8,176,119,89,232,241,64,64,170,207,56,52,167,34,168,150,38,235,128,173,132,30,24,208,
41,140,166,54,154,153,245,237,102,147,0,129,144,84,77,142,223,74,232,199,250,12,42,106,
19,204,234,248,39,7,176,154,187,91,56,25,198,195,237,205,181,97,143,115,57,0,192,217,
0,126,91,146,155,88,231,235,96,35,162,206,248,210,217,49,255,54,86,104,202,198,149,201,
174,20,95,238,216,160,152,85,225,204,162,192,105,75,209,79,250,140,127,72,45,244,113,154,
118,5,162,32,241,230,180,174,198,211,225,205,38,228,243,247,112,71,35,26,202,200,108,22,
227,179,151,238,80,200,254,208,94,17,16,118,180,81,212,156,45,74,125,199,184,96,205,6,
134,49,149,84,50,237,186,22,247,13,7,155,99,109,160,215,185,75,89,247,123,195,63,172,
189,19,31,67,100,217,205,44,132,207,114,5,180,182,61,48,175,109,160,174,209,253,182,173,
181,115,62,207,217,187,188,204,53,91,190,219,67,171,105,134,9,176,224,153,26,141,203,36,
101,151,19,57,72,215,185,105,127,42,28,101,90,42,205,119,130,94,54,220,84,237,161,25,
158,137,217,29,124,189,43,3,159,197,188,14,202,41,48,135,215,40,142,76,13,30,202,231,
240,175,16,92,52,45,227,179,223,29,42,173,51,115,122,48,200,175,117,210,77,14,226,201,
105,97,95,243,36,214,19,93,107,207,211,194,238,42,177,180,130,158,69,206,118,222,156,9,
12,129,88,44,243,171,114,78,150,252,147,25,11,127,140,99,53,17,194,84,18,203,76,76,
98,115,94,200,171,177,111,0,39,214,201,227,154,4,149,158,60,143,180,229,3,132,26,148,
170,91,27,85,82,180,103,252,19,242,223,67,207,40,163,154,38,71,129,231,249,189,106,206,
48,197,49,251,62,195,53,68,132,36,207,138,245,185,156,104,227,164,92,103,30,248,94,22,
214,235,232,127,3,25,126,54,23,187,164,131,20,23,215,81,119,163,240,205,136,35,156,139,
106,146,46,237,172,45,154,125,126,73,172,144,233,177,144,111,13,239,19,236,17,215,232,53,
151,150,245,66,69,37,124,84,140,98,236,184,186,1,133,91,72,2,27,248,171,137,192,58,
103,28,212,161,85,19,233,9,138,164,106,118,53,70,87,204,184,47,249,228,202,25,147,10,
122,131,210,135,47,93,250,156,217,178,42,202,208,24,12,96,203,85,54,93,161,174,23,171,
116,242,241,5,21,224,142,195,95,141,75,117,184,26,196,157,74,153,3,64,44,109,18,230,
184,185,96,0,35,194,21,97,220,96,2,98,142,15,135,45,59,246,1,150,243,106,255,65,
92,8,103,235,63,187,251,250,151,31,255,99,22,132,234,180,118,186,202,250,4,18,244,249,
250,214,13,233,252,122,84,81,247,200,197,187,96,202,96,250,214,88,217,134,19,6,190,84,
23,238,175,220,186,134,51,216,77,73,86,121,96,169,82,106,181,6,175,89,119,2,218,114,
253,107,43,195,30,249,16,180,168,114,197,117,40,95,17,127,123,163,52,13,59,203,75,209,
21,161,63,10,224,19,49,218,26,41,227,112,240,17,3,128,59,9,224,192,60,243,139,97,
170,29,135,28,72,201,208,84,145,200,12,238,51,82,149,202,122,132,214,187,94,7,98,69,
230,199,100,86,44,156,15,138,189,108,47,154,79,215,168,37,193,178,173,179,183,239,207,190,
253,165,55,127,63,159,26,177,174,44,45,81,115,221,113,37,210,253,248,182,232,185,115,11,
25,35,100,127,68,10,47,156,231,145,95,0,171,55,225,241,224,175,181,141,2,243,21,12,
142,185,89,231,59,74,115,3,212,80,235,103,182,185,216,161,211,177,53,151,115,180,85,100,
112,50,238,149,196,170,17,162,127,138,3,164,70,1,212,41,174,90,102,216,56,59,163,190,
102,218,70,52,47,53,178,103,176,32,232,75,30,234,15,246,111,189,245,119,251,103,161,200,
247,107,175,63,126,252,228,111,30,63,195,33,29,185,155,109,168,11,5,133,50,198,137,188,
134,132,128,206,86,243,29,244,213,89,54,160,103,199,174,13,216,153,171,13,73,38,89,23,
138,103,4,103,218,113,122,227,212,78,24,206,166,193,231,140,128,100,123,163,108,206,132,232,
179,38,30,179,244,194,197,76,168,110,35,25,127,92,17,115,233,138,64,162,82,160,55,220,
195,139,160,49,46,125,207,186,84,253,179,139,253,117,24,171,103,207,62,254,226,59,69,234,
174,11,132,34,131,168,30,105,58,38,202,66,241,32,97,33,44,244,179,91,183,245,45,95,
190,94,103,151,217,53,144,37,158,197,199,214,72,24,130,194,234,107,232,125,98,150,206,183,
238,82,1,219,213,72,162,157,57,147,84,14,217,109,14,161,46,220,190,248,68,10,211,107,
60,118,28,208,140,2,211,101,3,27,246,206,48,160,218,8,97,96,95,251,224,217,135,177,
210,254,157,47,255,232,71,127,240,71,47,15,213,36,144,12,49,189,47,169,191,73,71,226,
129,213,46,116,24,230,221,217,47,79,195,225,93,224,112,122,41,160,152,88,31,213,113,164,
109,14,112,28,151,110,185,247,126,50,192,88,4,85,186,20,212,79,129,205,206,5,161,240,
108,8,45,143,163,242,230,130,182,174,116,248,142,196,79,138,68,165,72,80,138,222,252,231,
222,122,2,108,224,251,235,54,178,63,252,247,79,254,243,250,195,247,62,185,170,156,59,99,
145,28,95,228,170,115,97,116,57,149,21,8,122,67,127,142,214,115,95,123,236,211,62,113,
225,252,104,224,84,61,130,112,56,2,172,168,246,53,249,126,37,86,55,17,54,246,85,214,
107,62,2,30,31,208,238,12,213,155,208,52,157,177,152,244,124,203,163,247,207,87,215,251,
171,107,209,243,158,93,221,255,167,111,191,125,255,147,79,222,248,157,135,195,13,45,39,219,
207,17,58,104,157,216,87,210,159,195,166,124,234,103,125,14,27,75,222,107,149,32,237,80,
192,37,25,147,65,221,213,130,174,73,36,97,50,50,69,251,94,159,85,159,229,196,227,197,
144,148,67,148,75,108,3,145,41,244,79,227,223,200,24,75,195,5,206,204,119,246,111,69,
99,123,251,254,215,255,242,233,211,31,254,240,91,223,250,198,48,220,60,96,212,199,32,134,
99,200,234,80,57,244,12,200,11,169,239,212,174,25,73,103,245,133,92,111,237,245,246,54,
141,44,115,123,6,188,183,220,11,62,77,87,89,27,117,36,220,185,195,104,252,100,116,22,
255,157,135,197,93,206,88,201,127,101,250,9,209,138,58,13,49,210,202,115,66,61,59,23,
146,82,28,174,187,79,246,253,135,96,93,60,92,47,221,253,198,227,127,248,219,143,191,126,
247,245,191,255,83,51,210,181,117,82,70,73,68,81,75,227,2,206,73,236,47,75,255,249,
183,52,50,113,116,34,32,35,85,80,29,15,73,170,190,32,131,228,171,49,105,171,41,234,
148,203,136,59,91,20,194,208,70,212,217,219,171,132,115,73,205,108,33,52,178,151,145,168,
147,226,82,127,178,239,175,175,174,136,229,31,121,120,62,247,131,255,248,151,123,39,239,197,
200,192,208,153,109,44,30,16,230,243,188,20,186,24,170,213,78,115,18,191,112,235,101,142,
97,239,157,65,227,134,157,233,32,130,241,150,48,133,172,212,169,90,247,164,147,75,213,160,
186,54,30,173,125,62,38,67,154,139,162,225,2,13,233,146,186,98,148,187,35,156,194,123,
81,176,189,190,250,46,11,50,64,37,205,131,191,248,201,43,87,239,125,252,96,114,209,11,
97,196,66,244,120,110,170,123,95,124,104,22,30,135,100,187,64,158,207,140,132,95,75,131,
164,133,199,110,83,33,193,119,152,64,226,64,137,154,126,151,210,221,80,185,115,162,227,112,
70,19,64,209,91,86,151,36,173,230,71,127,43,193,23,82,18,219,46,20,33,49,153,85,
35,73,181,103,207,174,30,205,152,59,245,205,151,223,248,171,204,144,138,112,175,21,67,29,
231,122,163,194,78,183,122,100,102,204,45,50,155,66,27,192,26,128,14,18,250,112,219,49,
115,248,110,219,179,97,54,74,248,13,161,69,73,81,169,105,156,90,248,90,141,186,47,243,
154,86,12,37,3,242,103,43,99,159,151,74,69,204,93,202,9,223,92,230,227,2,241,159,
205,17,12,37,202,46,75,94,154,82,177,121,148,177,164,193,221,50,149,105,54,158,72,192,
185,93,200,161,111,190,187,220,9,147,231,98,119,199,52,90,78,41,153,250,157,139,207,204,
206,233,158,254,230,231,31,222,179,129,253,60,204,207,6,154,125,172,149,210,246,88,165,117,
244,146,250,118,133,99,15,164,160,192,171,137,132,147,160,135,55,162,38,222,136,147,0,88,
182,113,141,199,247,13,21,116,240,154,51,100,146,14,109,209,49,241,37,19,134,158,156,164,
208,43,112,139,2,91,39,140,189,67,77,237,133,236,23,56,50,72,34,31,232,155,137,56,
2,6,25,194,148,64,217,188,232,11,180,98,233,233,103,76,5,113,31,164,231,67,137,145,
102,54,46,166,88,123,76,66,81,124,78,197,210,218,41,167,37,222,239,178,109,3,139,171,
112,127,34,125,46,234,215,96,160,108,52,236,238,208,190,219,6,120,213,191,245,146,161,123,
244,231,95,49,72,145,56,219,82,150,49,210,150,5,204,226,197,229,37,244,237,234,98,119,
185,34,78,232,93,96,146,167,207,128,52,175,243,208,135,105,77,88,84,81,199,14,11,81,
65,90,125,184,217,133,11,135,4,165,29,128,99,222,35,63,117,225,106,186,2,142,149,144,
73,218,249,44,70,175,109,107,204,243,90,49,190,173,66,150,134,140,116,56,220,214,33,47,
189,30,84,49,246,22,239,195,66,211,175,166,177,219,5,121,66,204,94,113,82,14,116,30,
175,190,255,168,189,203,100,142,247,30,190,243,205,113,176,76,231,202,90,147,91,165,126,183,
82,95,166,143,18,56,190,113,165,160,65,1,93,122,195,32,11,131,5,86,10,214,187,221,
9,165,111,23,198,122,133,43,187,240,75,159,192,23,0,107,188,124,142,118,102,214,46,28,
83,176,82,24,106,122,60,0,173,48,4,139,43,131,74,190,59,176,114,111,60,171,60,64,
234,90,99,133,196,68,103,147,234,24,50,193,93,73,223,127,88,165,152,237,150,189,85,90,
174,241,10,232,233,230,43,28,97,141,244,226,113,193,101,244,179,191,62,123,137,217,75,191,
249,91,54,104,194,21,12,25,54,107,200,196,182,7,173,204,131,122,98,26,140,189,67,2,
229,57,240,2,239,230,192,213,187,91,32,57,49,17,20,143,187,203,231,186,231,47,56,74,
152,112,14,150,199,140,240,9,77,188,72,224,199,137,192,115,65,38,62,20,163,130,164,226,
11,109,21,76,46,126,137,228,226,172,23,175,68,11,156,187,234,197,225,220,247,159,165,81,
128,246,211,159,254,225,155,245,210,175,97,168,232,172,166,140,182,10,115,66,58,180,69,105,
20,20,180,71,112,201,229,47,184,241,61,143,76,252,145,161,158,162,96,80,171,30,215,34,
84,88,64,50,120,185,181,144,185,27,80,52,64,173,76,196,12,61,16,123,190,253,21,244,
254,192,226,14,255,147,100,67,212,72,134,233,255,90,203,247,249,139,247,129,5,92,120,101,
191,246,225,207,254,239,147,255,253,159,39,79,180,148,167,202,35,100,55,156,179,57,99,58,
100,80,126,30,19,132,47,122,115,136,176,154,247,23,114,46,86,184,73,221,225,190,186,163,
204,155,182,18,220,48,129,236,117,76,180,231,150,242,60,108,159,220,192,230,22,234,103,164,
169,236,56,30,7,55,227,234,13,152,126,156,165,252,210,219,247,255,253,95,159,254,224,253,
247,191,240,95,50,165,226,55,253,57,79,133,29,173,192,178,18,163,96,73,248,154,167,240,
195,233,233,10,135,17,105,237,65,34,129,122,66,163,8,125,55,147,1,127,116,245,123,251,
71,145,92,247,221,119,223,125,32,218,64,177,199,157,0,230,76,167,174,81,190,35,191,70,
243,214,92,227,104,235,106,98,93,118,131,229,39,31,136,144,31,55,144,21,240,140,207,153,
247,28,73,131,46,230,216,129,5,107,142,197,216,243,147,21,210,41,92,208,19,184,13,141,
240,29,79,224,139,194,131,187,64,225,191,29,7,133,14,75,252,228,33,28,43,120,225,200,
87,190,223,119,241,123,127,213,16,150,11,61,146,198,169,117,162,245,167,149,168,244,191,73,
72,254,116,173,136,52,218,8,215,119,38,225,30,193,152,204,154,154,26,21,187,9,14,3,
255,61,92,70,226,9,236,167,171,1,250,120,130,55,232,228,116,72,132,230,167,76,104,142,
55,6,94,113,1,175,184,192,87,238,182,187,197,28,126,223,10,250,60,222,158,214,162,76,
83,100,64,136,193,31,93,223,255,53,80,35,144,155,244,222,195,7,46,227,64,119,161,250,
92,57,197,169,176,134,43,77,60,149,55,116,206,79,160,236,116,182,146,168,70,21,231,57,
126,209,6,252,201,86,180,120,6,175,180,9,169,4,208,102,56,249,131,182,138,232,154,185,
232,117,13,155,174,217,246,225,223,220,181,104,181,223,56,154,172,188,45,31,66,21,28,104,
159,130,154,133,79,97,108,176,142,135,43,31,122,248,82,229,117,159,255,94,229,65,140,161,
117,19,153,27,252,239,255,1,228,40,196,157,223,111,92,197,21,199,247,94,121,238,208,123,
181,138,118,215,107,123,109,71,225,165,168,73,95,43,245,149,22,137,138,62,84,145,129,8,
162,170,5,41,69,141,27,108,37,81,82,9,106,108,210,62,240,35,49,41,77,40,56,164,
13,1,187,236,226,23,158,72,20,132,212,135,138,95,81,41,170,84,10,109,233,191,210,115,
206,156,51,115,102,238,56,175,221,104,108,223,221,172,189,51,119,126,156,57,115,190,159,115,
56,243,158,245,205,28,40,253,25,132,164,207,7,21,5,129,210,33,173,138,43,240,243,165,
236,175,34,236,185,66,159,63,151,71,159,75,226,65,218,66,208,255,85,104,243,183,179,239,
233,209,167,113,40,115,64,24,177,123,97,218,33,206,23,37,194,18,131,195,32,101,216,112,
67,88,220,23,3,40,253,54,24,37,72,31,31,9,203,92,71,188,43,90,50,70,163,32,
85,170,196,200,56,236,30,48,200,9,245,204,204,242,129,11,118,193,170,14,116,108,229,160,
51,239,169,228,225,143,58,52,179,251,131,72,9,70,20,58,152,176,51,132,163,38,32,56,
134,224,33,159,10,36,15,208,183,97,213,115,122,168,194,229,193,69,211,20,199,30,114,254,
161,255,55,218,46,161,69,19,226,149,16,7,3,203,85,31,147,1,68,97,252,240,154,255,
36,227,128,74,255,165,3,119,99,168,14,197,231,224,216,41,220,225,162,27,10,40,49,169,
92,198,21,26,197,56,194,240,67,88,230,59,131,83,142,216,214,64,102,46,240,231,88,128,
140,168,238,46,101,38,66,179,26,47,240,182,192,151,25,12,200,66,31,161,70,167,19,117,
220,67,227,151,165,13,59,239,190,27,48,227,200,208,53,204,23,113,138,26,10,52,98,29,
168,100,45,39,190,123,193,196,44,140,180,224,64,63,145,93,163,189,66,76,61,24,124,16,
181,212,243,145,206,80,144,50,222,77,156,191,0,151,158,1,176,244,112,122,17,203,104,200,
190,16,220,109,81,175,58,60,4,57,210,23,127,253,228,163,15,25,142,14,55,116,97,136,
55,150,0,147,158,107,69,50,83,200,53,82,96,148,97,97,203,34,19,26,230,14,148,3,
103,28,162,205,48,234,142,147,66,33,24,157,249,226,56,105,90,204,0,210,237,98,111,192,
28,150,93,220,135,116,177,126,196,23,135,230,231,13,58,185,79,43,20,121,44,82,56,197,
162,240,179,177,205,1,155,61,131,252,108,168,88,64,215,115,144,231,241,111,118,58,31,252,
237,163,143,60,47,157,153,233,181,45,53,40,144,152,233,101,161,99,35,149,0,221,111,136,
25,177,130,60,112,229,158,172,113,157,43,160,82,208,163,16,12,142,226,209,26,77,120,232,
201,150,9,211,232,202,3,56,138,241,57,130,161,62,14,211,239,86,73,116,42,161,15,2,
237,41,252,31,200,1,135,171,190,152,235,194,80,135,81,59,211,40,254,55,62,250,129,146,
68,20,42,34,65,15,18,185,165,163,66,207,56,12,236,128,218,233,97,110,39,176,242,54,
46,223,3,56,213,165,165,165,91,159,126,252,151,143,17,188,78,240,245,161,155,78,112,39,
130,0,117,107,168,213,146,4,106,142,177,37,202,116,254,209,214,140,213,65,174,135,28,226,
19,242,16,115,124,194,82,167,11,51,212,141,100,148,66,75,6,57,204,100,10,224,118,28,
90,12,172,221,70,0,112,124,20,210,76,17,150,123,159,119,3,52,98,144,138,81,234,89,
139,131,97,131,36,81,206,131,16,97,184,83,66,98,204,226,17,191,232,64,226,139,177,17,
175,77,129,77,108,104,144,111,195,40,127,100,7,200,105,235,167,238,127,240,193,63,94,248,
228,233,219,183,47,172,197,28,245,209,136,166,206,253,144,172,115,118,14,40,248,195,153,0,
174,119,146,81,9,96,111,113,210,9,141,226,174,21,221,30,219,182,176,156,53,8,75,81,
6,216,127,233,51,190,139,108,219,243,144,252,97,87,208,0,138,38,71,135,208,186,64,89,
196,160,35,15,12,6,239,20,182,177,230,94,243,134,190,43,166,168,176,189,252,110,8,33,
195,212,224,132,185,108,18,74,43,227,88,239,128,25,136,225,42,86,26,223,197,219,82,103,
158,67,92,31,126,167,222,12,43,213,219,243,116,67,46,31,234,92,156,188,5,189,249,212,
169,213,201,228,95,143,61,174,40,135,78,240,229,114,84,48,191,94,39,49,203,161,76,189,
193,23,144,26,4,145,14,199,186,250,190,112,130,1,206,34,193,135,40,112,63,104,210,118,
223,11,141,194,17,181,138,119,200,113,108,34,63,87,161,81,238,122,178,104,95,241,46,21,
17,72,26,111,214,62,44,14,6,29,159,103,52,177,51,6,191,192,199,159,169,176,24,184,
71,85,157,14,132,122,102,40,184,220,62,221,164,193,208,125,55,53,167,238,245,143,110,55,
255,115,196,219,74,196,114,109,70,147,72,103,9,247,0,49,178,119,49,111,28,82,20,188,
245,179,206,120,254,173,163,176,1,127,232,177,213,175,191,30,159,57,19,206,160,221,194,230,
160,244,214,131,203,36,149,22,222,28,124,62,35,148,104,249,60,117,8,97,150,123,164,239,
190,39,134,249,99,201,90,119,144,1,243,107,29,212,222,216,52,107,69,164,19,116,110,141,
142,219,4,185,112,202,142,18,250,117,162,40,87,199,63,105,133,133,0,175,25,11,216,248,
83,70,33,53,37,221,216,84,68,17,119,115,39,15,102,218,93,193,248,28,34,146,158,103,
198,58,29,164,216,49,134,253,59,74,218,226,87,41,175,109,55,39,175,110,29,22,26,133,
100,9,42,76,215,17,132,75,0,187,156,139,215,95,56,132,106,162,183,183,54,38,213,243,
48,200,191,115,242,31,167,175,158,214,100,239,30,145,189,7,94,204,38,228,27,10,218,214,
137,182,99,145,150,213,195,221,230,0,125,185,72,41,203,166,155,205,176,97,20,44,210,131,
89,45,167,238,201,227,236,84,60,124,139,208,93,59,18,184,252,106,103,48,10,51,191,20,
83,209,145,116,240,106,138,207,9,229,24,201,193,85,179,96,213,74,78,42,2,169,123,126,
30,64,170,243,93,40,189,125,72,84,85,231,213,141,198,190,241,134,5,145,195,72,42,238,
114,145,105,100,6,77,92,248,128,195,129,19,207,70,71,22,123,227,101,108,139,5,213,214,
171,103,82,99,184,98,226,55,12,184,7,13,107,86,227,227,3,119,80,104,235,108,28,159,
192,250,48,121,121,130,61,233,245,141,205,19,95,173,158,246,50,27,235,180,99,70,197,80,
89,31,212,202,57,209,76,10,127,179,33,196,46,32,86,74,125,240,82,230,163,237,74,221,
223,72,107,198,30,4,203,100,52,233,49,86,250,1,49,130,141,194,89,74,155,58,100,35,
243,14,253,146,36,204,218,52,173,74,139,206,199,139,89,160,105,211,44,26,14,150,74,52,
248,67,13,60,105,141,54,118,101,225,147,27,186,190,215,193,254,3,174,172,30,167,196,232,
53,17,53,208,3,14,122,225,25,21,190,130,175,247,17,204,59,51,3,177,238,84,200,176,
29,14,40,193,17,254,227,40,183,26,27,166,12,39,214,145,102,81,195,111,3,152,23,161,
100,64,138,97,98,142,51,118,106,69,221,205,247,192,118,216,67,59,232,203,164,232,155,88,
246,59,167,137,99,58,183,193,140,235,155,135,39,207,142,151,55,126,62,217,194,67,204,49,
24,52,171,223,251,238,230,242,169,237,83,103,207,70,96,74,27,176,213,194,119,247,61,76,
205,124,122,22,211,68,106,250,25,251,55,174,141,148,156,199,143,43,49,7,107,2,124,5,
94,79,107,188,201,87,113,131,105,4,181,117,107,160,77,18,182,148,101,20,30,158,195,72,
107,20,5,11,234,249,174,17,224,147,215,117,188,111,156,143,171,227,178,17,26,43,42,32,
236,151,248,223,221,172,135,192,75,39,72,97,195,21,252,132,221,238,148,138,240,241,189,79,
93,244,52,177,214,101,192,235,81,47,116,201,90,96,171,218,148,195,36,11,14,250,219,100,
203,27,12,12,129,91,210,38,168,54,49,135,206,176,156,134,183,212,212,243,140,67,5,85,
180,137,180,141,138,156,96,129,159,35,140,81,50,163,186,86,170,165,189,122,107,188,246,234,
57,107,47,36,53,101,224,152,97,58,131,158,57,239,157,92,7,153,210,115,147,201,11,208,
59,39,208,59,63,93,91,59,115,198,90,175,86,100,144,150,155,51,244,159,20,197,128,77,
163,196,121,183,19,1,37,211,100,183,109,123,205,234,180,176,178,226,226,82,137,201,160,148,
4,184,206,177,123,173,10,123,32,129,48,121,197,88,226,107,9,164,57,208,155,128,64,125,
53,24,82,223,209,232,230,194,189,110,164,148,9,127,36,230,100,101,210,242,168,249,74,150,
249,64,163,168,252,125,20,132,173,188,187,86,220,18,159,119,134,175,81,197,199,199,0,141,
169,51,172,12,29,53,165,49,174,254,233,6,18,77,116,13,252,84,97,137,52,236,70,154,
189,83,8,36,210,4,246,135,88,250,158,241,229,6,43,253,36,71,162,77,154,79,61,72,
135,99,84,158,238,219,146,192,171,137,8,62,121,240,83,189,215,116,92,103,56,31,129,71,
194,26,98,167,97,31,40,216,28,134,206,162,58,111,11,58,254,50,124,127,2,182,252,79,
222,90,191,58,249,250,243,207,63,143,19,101,246,166,19,58,70,106,80,150,81,34,16,33,
84,169,65,233,149,167,193,238,76,144,200,177,108,38,135,176,10,98,222,152,9,194,74,118,
24,36,80,192,153,136,187,209,60,129,211,163,86,221,135,172,157,193,225,198,78,8,67,112,
67,181,232,232,194,230,168,119,8,38,220,114,155,66,224,98,106,83,32,148,217,172,49,104,
219,159,179,141,107,164,136,137,110,237,196,107,52,95,194,23,75,219,145,36,48,161,209,189,
63,56,138,2,146,49,12,30,185,34,161,49,250,166,44,125,143,87,177,144,74,39,108,1,
92,50,186,170,182,14,0,228,89,14,77,54,174,81,185,176,124,200,82,28,155,136,239,229,
153,161,225,26,87,17,9,78,227,59,52,128,111,47,146,149,243,101,241,246,155,28,194,15,
236,44,211,20,15,26,249,237,101,236,236,79,62,121,254,139,47,126,250,230,155,111,214,156,
66,67,50,120,229,208,10,186,211,151,38,195,78,241,118,110,153,133,101,152,8,29,85,68,
194,23,172,167,202,181,89,166,137,254,90,124,69,19,178,50,115,0,77,17,210,6,150,69,
54,163,103,164,37,78,133,170,222,58,118,161,205,117,29,79,232,178,238,136,201,20,35,68,
195,220,200,67,76,25,169,241,14,200,182,146,178,165,20,14,226,3,71,44,195,42,193,35,
69,167,101,62,192,145,243,170,114,206,59,111,249,139,119,33,14,22,83,4,73,145,198,98,
84,80,83,169,168,206,136,226,17,205,222,181,254,4,53,79,227,77,188,20,199,220,156,148,
153,169,218,37,194,215,200,20,173,237,19,124,224,129,208,241,177,131,59,236,76,234,71,142,
194,29,126,230,252,202,39,171,255,249,47,60,146,248,205,94,196,233,237,17,157,208,234,164,
162,242,105,2,33,180,110,193,193,146,28,11,33,210,157,237,140,156,10,36,35,2,41,99,
86,140,155,235,185,255,121,130,8,25,57,76,248,196,107,199,126,149,141,90,139,223,205,22,
179,31,1,38,22,68,43,236,129,234,225,69,153,167,113,48,116,54,3,137,210,237,193,147,
120,0,236,217,61,50,46,212,45,22,172,85,155,123,53,121,105,71,17,131,184,4,168,105,
18,78,78,19,240,35,85,21,233,116,43,173,169,14,177,33,129,75,85,230,226,154,157,17,
101,35,180,84,142,207,35,79,218,134,123,121,181,7,149,48,248,37,92,210,149,65,66,154,
198,222,123,9,212,139,91,219,203,20,164,142,7,51,43,183,55,159,185,178,242,227,171,95,
254,232,107,120,132,237,137,91,16,166,163,204,139,189,105,13,249,244,61,56,78,224,96,35,
203,41,74,140,97,91,241,254,10,99,86,250,204,153,58,75,67,44,147,74,162,18,131,202,
212,207,163,46,233,179,207,82,45,174,52,195,9,27,210,36,17,201,249,82,153,210,173,163,
73,87,119,34,129,197,215,138,105,216,150,251,40,156,87,216,54,7,197,99,59,98,122,239,
14,224,231,223,88,74,167,34,140,34,104,25,171,133,44,115,1,185,86,194,251,43,37,136,
71,43,34,76,169,240,127,92,133,42,201,123,16,179,47,91,252,97,189,247,76,123,37,186,
78,201,2,192,66,243,234,140,195,144,221,251,219,173,173,215,46,143,151,239,159,140,143,15,
49,10,238,196,7,23,46,92,217,188,181,60,190,127,105,253,196,191,255,252,25,60,82,221,
88,47,82,99,82,172,124,164,108,169,247,164,38,71,107,128,191,181,169,190,160,140,209,86,
101,203,151,31,171,155,11,49,159,217,154,48,177,215,181,40,141,166,36,43,22,102,22,128,
105,130,18,34,16,128,109,59,229,153,34,69,150,162,188,164,125,61,166,33,142,80,169,166,
178,137,6,211,223,119,218,54,201,222,201,88,57,89,10,158,186,212,11,169,175,213,167,130,
173,101,149,197,50,58,4,99,178,229,161,251,254,232,100,235,242,54,168,169,207,77,142,160,
73,255,217,211,79,159,95,93,249,197,59,47,62,181,116,13,231,162,150,142,163,33,14,176,
15,238,149,169,169,75,37,194,150,42,222,182,66,63,239,1,50,206,136,251,90,146,228,204,
236,93,134,147,208,50,202,241,93,120,152,4,207,47,252,68,251,119,38,202,77,17,72,152,
216,241,231,21,19,49,22,52,188,203,207,40,184,9,160,225,222,38,180,181,34,197,116,220,
125,19,211,224,104,74,161,47,70,194,219,76,188,84,139,242,46,175,206,15,39,24,138,219,
29,29,196,13,56,113,180,131,25,113,167,248,22,110,13,46,239,108,61,116,105,231,40,24,
88,20,53,0,221,224,66,177,122,229,197,23,143,239,220,218,189,249,37,60,162,0,88,135,
46,114,178,81,232,6,248,61,166,127,182,147,49,40,111,160,137,243,104,6,28,147,81,59,
13,19,241,33,202,20,51,67,206,24,205,180,72,169,111,54,233,51,54,9,214,75,239,146,
53,41,157,4,207,203,77,2,45,16,141,75,213,72,144,38,178,208,154,200,214,46,91,121,
4,35,173,22,159,244,165,221,209,175,86,120,179,6,3,14,175,16,230,16,206,222,202,68,
198,81,61,140,45,100,186,139,135,199,91,215,151,95,3,169,253,81,138,9,92,217,60,255,
253,167,62,121,231,228,135,183,225,33,10,184,136,42,25,200,51,221,144,167,87,101,87,228,
165,102,16,14,168,124,106,162,176,141,48,202,109,29,42,27,221,176,196,72,53,101,145,99,
151,69,240,25,31,163,227,7,122,32,254,168,116,224,138,131,106,246,34,229,21,105,202,26,
5,199,136,121,101,74,240,175,164,217,142,214,147,240,198,84,174,249,112,200,199,61,179,240,
41,146,18,185,55,31,108,24,181,181,245,103,172,16,138,3,152,177,57,44,56,101,71,160,
49,231,166,165,112,158,151,97,3,180,227,70,105,231,202,159,110,222,218,189,120,113,144,198,
247,197,151,225,25,143,161,11,169,192,4,12,165,70,42,25,205,238,2,185,87,117,159,188,
224,20,198,2,239,131,8,57,63,4,49,10,208,150,29,147,112,19,85,128,88,89,228,232,
232,158,253,84,208,132,38,64,12,191,155,79,182,45,49,65,172,149,46,33,129,140,133,149,
192,7,205,164,25,138,138,36,243,108,232,57,85,17,128,157,62,79,7,6,54,131,253,111,
27,208,46,64,0,99,173,213,58,150,35,112,208,63,13,62,83,104,175,193,208,159,53,214,
142,31,6,87,240,92,13,225,45,48,142,251,67,76,124,23,221,220,115,36,134,186,52,121,
117,114,100,123,188,236,90,242,226,234,235,31,223,248,245,230,123,31,254,102,67,237,118,168,
19,70,148,194,158,167,20,198,228,65,247,167,7,225,138,230,148,18,47,208,177,140,176,193,
146,230,151,18,157,133,125,54,218,209,253,75,241,127,194,108,45,210,152,223,128,98,243,11,
172,103,11,202,243,153,120,12,179,23,211,82,39,168,136,208,153,252,187,201,184,11,20,64,
229,156,232,138,44,13,137,104,253,217,57,40,195,185,225,44,140,32,56,176,65,164,219,28,
4,176,98,243,66,235,15,113,84,169,54,143,154,63,25,104,60,210,238,29,239,156,131,129,
54,169,24,129,113,242,198,13,108,72,221,200,220,144,5,140,153,98,88,183,160,122,170,193,
218,252,23,237,174,242,153,2,138,92,24,139,73,114,144,71,187,50,241,195,90,177,139,244,
100,20,241,251,18,106,169,114,51,11,128,60,222,153,100,208,46,28,69,210,103,196,75,95,
225,239,232,145,32,240,146,87,249,245,185,214,255,159,211,215,115,249,223,183,128,143,187,88,
174,242,208,27,71,119,142,114,216,250,210,225,7,78,173,28,186,249,222,179,235,191,98,153,
143,103,172,37,232,180,217,97,196,156,157,173,251,208,224,181,68,109,37,14,66,94,82,82,
52,150,70,146,197,253,89,22,119,27,178,189,164,61,189,202,49,93,170,128,111,137,36,101,
77,104,110,40,179,14,139,164,30,128,71,114,93,236,216,252,243,79,132,136,233,151,158,185,
117,126,105,60,30,59,86,220,157,184,99,136,187,233,151,72,188,153,29,154,66,115,252,84,
80,146,45,219,177,4,28,91,163,28,189,145,44,157,143,255,36,230,45,67,10,83,201,201,
243,153,199,171,74,17,193,202,88,245,222,230,18,57,220,35,180,143,46,174,109,14,31,220,
58,178,61,249,6,183,205,230,230,230,218,218,75,47,77,94,121,229,6,212,188,68,214,15,
226,154,250,38,161,247,38,228,203,28,109,48,101,166,37,44,102,107,50,180,115,213,14,85,
212,1,66,128,166,199,46,149,210,47,170,152,133,38,175,187,106,50,166,16,10,75,44,94,
123,225,242,214,17,233,10,55,214,183,110,140,151,54,79,130,28,30,220,162,170,76,51,215,
76,10,54,128,46,49,97,177,80,253,162,72,113,223,241,17,149,186,83,54,198,32,237,157,
14,68,201,200,247,100,52,186,72,84,143,126,131,10,47,128,206,119,161,59,59,90,232,1,
32,140,165,50,227,227,91,143,94,147,123,189,178,121,223,228,230,99,63,152,80,157,149,144,
85,215,179,142,124,165,69,161,141,133,34,79,179,52,119,32,26,91,93,85,149,42,189,197,
80,168,40,151,167,9,158,78,5,45,149,177,207,241,231,88,205,5,41,80,221,5,174,222,
232,91,91,7,183,61,230,238,217,155,247,125,245,112,109,156,145,230,130,84,203,86,14,156,
28,2,238,78,40,157,86,160,156,77,109,89,231,68,37,181,133,34,227,36,236,85,37,83,
165,59,128,108,28,20,255,131,180,206,209,221,164,112,101,234,35,111,60,225,107,182,113,97,
125,237,239,107,107,175,51,5,170,239,56,65,67,31,247,25,107,220,3,121,186,85,163,112,
44,219,190,35,165,187,13,214,167,164,97,45,91,38,43,69,56,85,31,161,236,157,72,76,
68,105,88,112,15,170,11,168,249,238,118,139,83,53,247,198,61,227,14,83,153,254,112,114,
125,101,254,247,63,241,200,37,246,164,9,98,73,10,86,207,21,224,133,204,218,82,227,28,
180,183,34,141,97,85,213,73,221,40,209,154,222,180,51,99,37,248,34,250,92,30,97,196,
55,226,208,243,7,143,142,197,182,249,231,139,39,175,30,75,232,38,13,124,222,18,129,52,
96,74,82,237,245,144,41,82,97,187,119,117,217,60,68,168,78,1,239,129,166,22,85,175,
13,199,243,52,194,70,1,231,3,93,149,207,243,137,246,194,0,160,209,126,18,16,83,205,
230,174,1,74,228,200,178,88,112,191,91,189,240,248,177,211,27,235,171,41,202,69,253,12,
164,18,36,128,52,157,190,138,218,246,124,143,78,225,8,31,104,92,67,236,172,192,203,100,
45,64,249,51,114,175,90,126,157,196,25,86,199,103,142,173,172,128,33,175,171,70,251,89,
79,74,10,110,220,110,155,176,227,2,246,128,154,208,39,150,67,87,26,3,19,241,61,191,
229,122,0,204,177,55,111,126,180,217,7,85,50,84,119,10,96,29,68,68,193,186,77,9,
16,3,159,31,185,129,129,50,238,41,190,166,222,129,234,207,41,190,198,183,113,59,117,219,
108,13,120,169,59,154,66,158,65,210,208,68,219,104,93,227,132,48,154,117,28,14,215,174,
24,138,11,77,106,247,207,214,218,185,148,158,123,36,243,89,228,137,201,206,20,173,57,223,
106,42,64,66,54,10,144,242,174,58,60,245,57,209,187,212,214,2,156,18,229,221,129,3,
78,148,183,115,121,178,189,195,204,24,48,91,174,94,157,124,188,187,123,108,13,238,80,151,
88,98,92,247,134,110,4,160,114,232,170,223,104,58,9,183,231,104,10,24,4,4,182,24,
33,98,101,180,63,230,149,56,244,129,7,146,88,15,36,65,120,69,223,230,194,153,50,128,
146,216,81,235,195,104,217,41,94,85,182,101,175,53,185,100,153,26,102,32,23,252,197,53,
150,227,84,44,31,30,47,95,55,178,193,58,189,114,229,203,111,159,59,247,80,26,10,21,
148,242,139,93,44,136,112,106,226,142,6,95,123,253,169,30,117,52,132,130,76,137,28,189,
143,47,49,20,68,10,0,61,34,74,5,250,231,112,182,131,63,97,52,198,192,248,131,131,
50,49,123,3,212,201,91,178,190,67,37,73,12,171,20,137,5,40,9,248,66,192,25,254,
251,133,107,11,64,255,61,66,192,14,18,181,62,184,122,117,247,157,179,103,225,211,246,34,
0,10,168,231,71,139,163,152,144,160,46,4,122,211,149,254,147,212,29,209,52,251,71,132,
109,160,254,162,215,161,126,157,193,127,85,153,65,209,138,7,107,232,99,249,65,16,198,192,
1,102,132,130,55,51,200,45,207,174,158,127,234,253,247,5,26,1,5,209,8,163,70,243,
120,160,18,242,137,229,86,185,179,198,78,81,65,115,53,208,101,232,179,160,200,30,177,94,
240,126,213,17,145,182,180,159,160,37,221,208,202,110,25,135,109,231,113,232,112,172,109,94,
219,221,221,93,138,163,236,240,199,152,97,2,132,47,234,70,139,92,0,114,178,191,119,192,
21,36,28,120,205,245,65,152,89,217,126,93,77,17,31,252,102,146,193,83,57,16,104,16,
88,160,42,32,134,239,45,82,105,144,104,20,200,15,248,232,132,63,226,31,171,244,11,81,
148,14,165,183,207,49,23,230,177,32,115,1,126,135,23,133,7,57,114,39,240,17,60,15,
161,167,121,7,251,166,17,107,48,189,143,202,52,242,14,26,205,59,152,118,191,229,238,235,
83,74,107,126,50,225,21,24,197,39,200,241,8,140,230,17,224,51,194,3,144,34,122,255,
82,41,231,95,53,101,136,84,146,111,250,60,82,212,255,254,218,41,253,61,232,64,134,168,
236,84,188,154,191,112,106,126,247,103,126,24,73,232,79,228,146,87,166,49,141,97,97,178,
182,243,127,122,220,157,211,229,39,216,216,188,118,191,105,147,245,84,52,234,255,0,220,36,
204,157,223,111,28,87,21,199,119,71,190,115,203,140,70,233,238,122,237,216,177,65,138,154,
40,248,149,190,129,68,73,160,15,21,15,173,211,84,37,85,84,59,105,17,117,131,87,251,
156,102,189,229,1,65,132,210,16,165,161,73,41,74,75,83,217,75,37,132,68,31,42,196,
3,143,32,241,132,4,148,191,134,115,206,61,231,222,115,238,140,165,242,198,182,99,239,110,
214,246,204,157,59,119,238,143,239,231,251,237,250,91,93,120,253,186,121,44,7,112,95,109,
197,241,63,179,12,255,211,227,86,39,130,143,255,42,159,32,45,80,11,227,111,20,198,223,
137,254,15,16,227,71,100,127,125,25,49,126,141,237,227,76,210,163,56,68,73,215,9,124,
108,227,171,234,177,121,42,80,252,216,180,33,45,138,88,232,106,192,254,129,83,94,91,213,
211,244,43,154,234,31,134,101,211,81,200,193,33,101,28,242,197,56,135,139,240,188,171,131,
128,87,126,0,247,13,138,107,20,217,232,71,139,56,21,185,159,40,254,85,132,190,87,152,
163,98,168,190,132,95,90,34,105,209,39,221,111,175,47,51,91,37,211,230,72,104,7,181,
112,83,243,106,209,16,251,33,232,58,83,99,184,8,194,174,178,3,184,115,93,20,255,62,
161,2,48,213,28,120,88,226,247,195,180,35,95,15,52,215,83,185,176,222,196,147,71,165,
244,32,240,11,72,151,121,131,89,128,65,163,103,54,75,198,248,161,193,168,137,42,135,13,
102,132,201,106,160,198,241,102,72,13,36,138,31,81,19,228,77,98,73,29,237,197,211,55,
155,161,201,1,111,171,248,221,139,130,43,112,252,36,203,114,42,38,202,49,193,223,139,211,
133,66,240,135,25,3,10,14,71,30,190,34,36,165,6,114,191,143,187,14,86,4,224,73,
224,250,204,197,68,147,186,101,64,98,192,207,122,140,216,59,114,240,17,213,19,239,1,153,
220,184,165,168,254,93,124,48,209,159,168,126,58,193,184,0,65,248,36,74,231,251,72,246,
131,24,135,194,97,244,4,78,95,92,21,68,89,142,229,232,73,76,76,56,60,160,194,190,
6,231,132,178,9,129,21,72,190,83,57,19,240,94,16,198,47,67,137,64,189,99,178,233,
198,198,32,110,120,76,64,239,35,193,191,57,94,217,0,148,63,150,255,173,64,241,95,130,
35,217,189,112,6,31,1,226,63,9,16,255,42,65,255,184,14,137,216,9,109,212,179,236,
155,229,6,6,247,99,155,43,157,141,138,93,231,192,214,1,244,91,168,225,130,220,42,88,
199,65,178,31,14,140,76,34,176,218,161,65,1,190,207,29,20,50,40,208,122,32,180,214,
197,147,35,18,32,56,47,0,238,47,15,101,25,21,161,125,5,238,15,53,8,61,98,16,
95,12,11,208,99,9,129,242,51,103,252,75,194,224,175,50,131,31,142,15,142,149,54,70,
190,37,205,139,39,53,10,209,9,198,8,97,199,203,137,120,231,170,133,191,39,60,19,122,
57,5,108,125,201,236,50,51,37,112,210,202,176,66,27,25,252,96,138,71,62,60,196,12,
6,6,31,144,99,34,74,241,43,182,1,36,4,105,78,180,165,214,194,224,15,165,11,179,
194,174,25,193,144,192,2,226,43,163,209,72,191,168,148,225,193,40,104,150,71,217,199,71,
180,186,141,87,221,98,235,93,184,215,223,187,12,198,15,47,237,92,159,76,102,147,157,157,
167,159,126,235,207,191,209,234,78,44,144,248,58,56,230,120,13,217,7,225,76,17,108,67,
104,204,88,4,241,26,175,60,51,135,194,45,111,193,157,148,108,98,204,216,104,22,133,154,
190,173,177,197,164,82,198,180,52,248,133,112,34,150,68,169,75,165,138,253,80,154,9,74,
170,138,172,136,134,233,224,3,130,171,158,138,24,224,36,171,187,209,236,133,32,249,197,94,
137,37,116,239,44,172,146,236,1,36,255,251,163,35,40,158,237,103,118,227,189,69,132,58,
105,30,33,151,174,126,89,75,231,124,126,198,134,102,34,49,175,222,19,136,140,202,91,57,
30,196,157,242,1,251,19,88,134,252,71,104,235,209,119,157,21,213,19,170,30,47,19,103,
178,168,112,226,188,162,174,36,95,174,33,80,23,133,119,75,134,170,199,19,0,52,125,9,
21,27,182,165,50,11,100,170,177,96,75,143,20,61,192,211,101,170,192,112,6,8,151,151,
215,72,68,55,92,125,113,169,119,136,67,123,216,194,137,74,61,122,253,60,123,4,128,161,
101,152,160,245,92,88,156,99,133,24,142,86,158,12,254,95,112,178,215,239,156,238,29,29,
93,134,102,229,224,96,182,187,243,252,163,109,123,174,3,220,81,25,75,123,5,189,59,231,
90,252,216,151,241,85,63,190,62,196,193,111,116,15,139,142,165,81,168,230,244,241,73,242,
154,86,174,5,13,76,96,98,117,93,161,15,21,114,209,178,112,142,225,250,60,122,177,215,
235,235,245,232,8,39,182,51,126,105,237,6,64,253,30,73,25,176,181,227,13,48,215,245,
129,248,159,198,233,9,114,190,232,130,234,165,1,91,17,164,53,228,46,41,27,133,160,246,
32,104,101,8,141,37,213,165,161,90,232,251,146,143,74,215,155,76,188,174,228,200,152,90,
55,10,104,244,71,139,245,249,98,239,222,195,249,195,163,199,48,30,220,253,235,246,246,100,
103,123,219,185,23,36,81,83,170,141,18,143,181,188,191,91,77,131,203,155,142,22,24,85,
116,134,150,36,26,74,68,171,36,207,68,65,133,189,0,124,87,236,185,99,136,180,106,157,
204,224,21,17,88,85,46,144,145,132,81,243,195,89,81,66,97,215,204,11,21,22,232,12,
169,159,114,228,137,210,119,130,22,98,7,198,49,37,229,196,50,137,73,125,252,122,34,16,
247,39,104,131,17,49,118,146,150,184,205,95,202,236,177,53,121,95,25,242,158,233,123,216,
131,149,224,224,145,52,173,138,126,243,109,227,21,121,7,157,90,170,56,231,22,222,140,147,
13,40,111,151,42,85,29,239,152,211,138,249,38,244,153,245,165,227,68,59,35,137,191,120,
230,228,226,237,117,152,67,198,156,173,253,237,131,223,238,124,67,53,74,158,205,90,236,4,
163,115,255,227,77,167,181,196,166,145,252,66,205,48,216,16,95,245,76,175,76,248,42,120,
28,5,91,30,103,112,113,207,55,252,142,54,90,81,232,86,244,236,201,48,45,94,156,110,
69,110,130,158,124,35,170,124,81,209,187,44,206,62,211,117,106,38,63,36,214,46,137,173,
56,53,119,39,212,3,125,21,235,86,237,50,92,254,32,179,237,169,146,85,140,167,86,123,
196,87,25,149,135,239,132,44,135,177,190,249,110,199,31,241,21,35,121,188,8,247,3,226,
214,65,52,41,70,142,107,41,213,212,192,68,103,214,51,182,126,86,58,227,58,23,159,178,
5,77,78,21,161,202,231,135,175,67,116,202,203,20,26,123,25,199,34,175,126,241,143,63,
189,240,151,63,92,223,62,56,248,249,13,45,107,198,45,143,80,86,34,16,205,249,196,230,
4,171,12,142,163,66,115,130,41,139,9,136,164,225,98,110,178,226,115,178,76,72,42,86,
166,51,169,41,119,63,220,41,248,53,35,97,54,245,157,178,8,100,115,97,137,101,139,83,
56,151,5,222,179,50,53,136,202,209,138,8,154,52,207,232,181,71,148,3,122,100,37,142,
35,161,9,46,241,184,176,137,11,125,50,71,102,151,108,234,69,77,95,191,92,18,44,63,
11,223,136,235,113,178,16,165,98,57,18,154,63,96,52,31,198,242,131,128,230,83,221,52,
104,126,144,157,246,117,0,97,193,137,207,161,238,134,78,165,2,80,213,69,156,80,235,240,
28,116,220,158,70,234,158,85,127,117,101,103,230,19,164,31,92,176,34,161,223,193,231,71,
30,195,208,81,9,107,108,85,82,134,53,5,209,144,10,250,224,141,119,23,139,215,30,192,
13,124,113,247,22,92,228,55,110,252,251,63,175,76,223,124,19,122,123,255,218,159,42,41,
167,212,80,179,78,156,91,89,184,76,167,147,48,180,40,145,12,114,40,238,75,73,113,21,
85,168,201,154,103,84,110,56,177,92,229,183,243,62,200,10,125,28,203,66,227,229,227,237,
17,151,251,171,170,72,104,113,175,223,238,123,10,63,239,35,108,89,177,21,93,108,11,18,
103,80,201,192,76,254,169,80,188,60,54,36,220,190,12,98,59,19,89,22,211,84,106,87,
109,98,230,225,29,215,98,230,75,151,152,121,58,188,192,204,187,116,5,27,102,190,242,60,
195,21,158,18,116,233,147,166,177,140,36,112,7,66,156,150,16,21,51,207,85,47,3,100,
179,74,87,89,8,32,88,231,132,13,251,135,80,232,175,223,191,12,11,189,159,44,246,160,
138,93,69,173,227,207,126,247,193,131,231,95,249,219,193,238,165,100,217,210,8,239,51,88,
86,15,125,247,142,22,17,182,15,40,70,108,66,193,235,196,101,19,163,22,181,2,133,142,
28,38,123,209,216,165,151,139,199,241,76,136,161,218,171,228,136,43,151,128,106,27,152,11,
86,24,123,136,65,86,162,191,158,166,218,217,41,71,25,5,154,219,14,159,82,211,69,245,
62,51,71,107,221,13,153,94,119,233,179,117,36,216,121,192,200,85,115,192,73,66,209,122,
47,81,236,77,162,216,155,22,197,142,67,93,135,62,176,68,177,87,150,199,172,34,181,14,
27,85,193,178,78,116,165,177,224,141,191,221,104,95,204,135,154,228,86,130,255,75,67,88,
119,0,254,25,183,214,22,123,180,27,66,170,162,184,170,115,15,162,205,46,211,13,250,104,
15,197,8,63,190,254,171,233,223,63,216,191,54,185,240,153,92,191,114,251,80,247,207,28,
69,114,149,81,202,200,11,43,162,208,247,66,30,190,22,122,56,148,181,174,206,100,149,21,
25,163,128,95,233,158,233,162,249,104,165,220,133,10,151,92,210,100,127,68,197,36,88,102,
11,224,85,38,78,134,146,212,103,89,241,145,190,74,55,62,221,177,240,150,25,84,67,71,
83,193,77,19,235,77,245,110,57,52,32,27,107,177,117,181,52,196,45,90,211,110,206,210,
115,174,213,26,99,47,45,198,78,247,149,74,131,67,241,52,121,159,212,131,101,165,86,154,
155,70,133,63,169,76,154,14,253,1,187,144,212,93,6,102,214,136,33,179,168,128,149,143,
49,14,247,3,232,11,113,240,143,177,194,158,62,127,249,18,82,56,159,125,246,217,249,201,
245,219,243,249,193,193,214,149,43,179,155,91,127,156,13,140,53,114,29,3,106,52,69,41,
127,64,205,104,10,83,16,161,169,14,167,61,131,1,171,186,209,226,211,133,56,244,140,230,
104,53,103,168,178,113,66,180,175,50,132,168,19,144,204,157,164,149,53,134,177,125,105,223,
163,206,203,87,54,152,42,231,168,125,222,80,228,140,121,101,124,5,205,145,145,135,73,48,
162,241,97,197,162,84,52,93,173,56,142,54,63,206,181,211,240,226,46,201,255,248,231,43,
237,197,68,15,154,140,94,220,191,124,119,107,111,113,120,255,67,90,227,250,224,193,43,223,
191,61,189,51,189,118,225,157,56,53,206,127,75,50,197,194,66,79,51,24,25,86,46,180,
83,85,60,191,29,231,75,141,8,179,247,43,215,41,221,76,224,145,231,94,88,52,130,200,
253,2,194,51,159,196,190,253,190,224,144,209,98,195,198,217,22,138,204,174,108,191,182,242,
213,49,109,124,154,106,195,125,22,140,140,189,7,12,152,29,36,36,62,193,177,114,131,50,
55,42,89,167,174,163,243,202,49,52,118,140,43,115,145,192,214,122,200,34,170,141,209,200,
133,182,72,95,75,185,183,108,104,204,192,109,180,146,198,151,35,234,186,211,194,231,227,197,
179,63,120,124,184,24,126,180,32,249,197,245,207,111,188,58,153,239,220,126,231,39,187,77,
150,202,41,163,33,234,151,214,92,61,210,132,220,72,174,140,17,91,86,164,42,80,177,80,
210,104,41,141,83,161,119,209,2,193,248,180,104,221,37,45,114,40,125,187,134,177,11,107,
116,21,33,106,115,9,187,208,177,112,169,45,50,211,193,222,66,212,62,218,37,241,90,131,
64,212,184,120,199,110,210,117,75,48,166,223,240,74,17,95,151,165,86,215,123,151,236,14,
179,155,117,126,249,84,106,2,147,59,71,184,6,93,150,114,138,237,200,14,230,253,81,2,
128,118,14,232,100,59,182,80,117,239,210,226,234,227,211,139,175,207,15,63,33,37,202,193,
205,79,191,184,254,254,251,243,221,125,185,229,12,226,173,167,49,39,95,92,30,20,78,237,
213,188,195,40,122,93,169,198,223,171,153,251,44,216,177,21,32,92,24,156,222,25,111,98,
89,58,233,39,59,18,5,218,37,180,182,207,112,82,176,230,9,187,163,238,193,10,159,150,
137,138,8,208,251,216,182,38,218,183,180,72,64,89,107,124,58,225,208,188,32,107,116,116,
69,119,106,171,210,216,69,95,186,84,36,101,123,6,147,218,94,238,102,6,14,82,38,133,
78,19,252,245,120,177,53,191,191,53,127,49,228,35,92,255,244,243,111,189,53,253,230,190,
54,31,111,56,157,154,33,104,250,46,231,72,174,94,237,167,34,163,211,148,179,174,153,89,
49,34,53,212,104,101,172,241,124,180,142,81,166,178,233,68,197,87,113,250,185,215,151,185,
17,161,56,156,63,30,146,46,52,36,237,76,230,152,86,216,155,155,1,159,170,66,32,104,
173,1,85,196,112,152,8,29,133,178,150,57,14,34,239,198,43,134,188,11,66,181,23,23,
15,159,123,251,189,71,76,222,157,189,125,235,254,63,63,156,238,76,45,192,28,134,241,25,
192,92,153,101,197,100,95,72,194,29,234,56,240,36,14,44,207,213,85,168,25,14,107,95,
29,98,235,139,224,236,234,251,176,122,128,17,8,61,175,200,214,140,224,115,138,23,74,182,
108,26,80,206,32,213,66,49,146,154,32,234,167,194,212,201,181,17,48,110,131,180,97,136,
144,131,40,69,244,187,209,128,49,221,181,134,226,226,8,236,233,202,152,231,234,89,191,180,
56,189,245,211,211,162,24,154,78,21,57,12,11,154,227,48,101,13,11,89,184,188,201,236,
48,185,99,98,10,37,122,0,15,161,40,139,160,32,162,69,56,41,97,12,128,192,227,172,
161,8,75,3,146,166,80,137,158,129,236,18,27,236,90,108,112,161,216,96,203,2,247,163,
231,81,209,98,127,139,34,43,105,220,31,98,121,97,67,47,185,97,48,250,212,52,26,149,
44,173,80,142,135,158,106,141,139,131,84,114,6,133,210,240,195,113,112,80,64,84,123,104,
89,94,81,96,205,159,45,62,94,176,126,245,253,221,171,211,233,202,184,245,24,9,80,42,
88,34,79,240,2,165,59,172,112,57,25,134,22,99,44,18,164,116,81,175,48,38,215,229,
170,226,67,239,1,123,29,171,104,34,218,19,149,171,187,229,137,4,45,44,101,43,40,54,
138,178,92,162,108,181,7,142,81,237,138,134,29,234,130,161,110,81,98,1,123,119,146,225,
102,32,110,1,97,31,103,5,115,103,241,203,98,1,248,82,120,117,225,234,123,187,7,84,
178,10,205,148,254,254,56,209,234,180,200,143,66,38,252,156,38,212,160,238,233,57,157,158,
180,122,153,93,81,139,223,138,20,173,51,92,173,161,104,93,97,44,3,34,94,30,41,216,
154,41,216,147,171,150,106,93,181,84,43,87,251,31,45,245,96,37,88,242,135,158,61,152,
95,181,60,42,18,203,32,167,67,38,181,8,34,20,51,51,150,110,106,81,72,158,225,185,
101,92,70,14,59,38,127,248,220,252,116,138,249,129,253,65,144,20,107,157,31,175,14,157,
9,195,41,36,173,32,55,124,210,140,167,10,39,230,254,101,135,43,137,154,100,46,58,201,
51,23,117,226,2,81,20,69,210,217,70,71,164,82,142,97,237,238,249,197,87,184,13,153,
76,118,62,223,221,13,228,170,47,240,32,86,135,130,247,23,218,231,161,48,252,102,219,168,
91,131,123,173,119,21,151,104,144,68,21,54,86,90,86,186,76,41,241,134,72,5,68,179,
73,213,224,214,209,122,33,213,224,210,100,134,20,170,222,226,236,103,95,217,108,41,248,178,
208,244,184,17,54,176,17,65,203,67,71,89,79,164,94,119,138,146,117,93,249,221,2,225,
102,0,106,242,64,105,74,1,54,4,198,132,13,112,42,193,248,14,159,122,184,23,53,178,
147,217,65,58,68,71,155,165,141,83,195,212,239,112,8,208,1,215,237,221,85,26,4,147,
134,156,232,82,239,197,117,199,241,137,11,82,243,170,148,103,206,217,81,70,173,237,31,82,
164,113,29,215,14,16,30,59,53,96,254,116,152,184,204,115,175,189,55,142,244,226,228,234,
164,252,245,58,158,98,2,146,138,85,79,155,107,185,98,100,23,72,190,224,157,75,115,108,
203,28,59,13,10,227,99,210,146,65,35,220,63,77,91,10,21,112,233,206,217,151,89,99,
189,116,229,202,197,171,223,219,222,159,205,38,184,135,112,215,43,134,140,70,231,174,13,218,
96,200,121,213,185,15,163,175,200,82,114,121,187,140,253,169,9,125,26,4,118,18,190,49,
96,216,115,103,31,157,57,44,24,154,251,197,11,23,102,179,155,26,182,111,5,118,88,111,
210,100,225,101,170,113,30,59,95,119,197,206,43,238,136,87,29,25,127,12,0,218,102,100,
166,216,23,98,239,185,115,15,30,11,33,120,243,187,147,107,187,15,78,33,32,88,133,136,
119,220,170,180,140,144,135,250,106,91,163,162,37,145,209,34,26,99,246,213,17,87,193,63,
80,178,253,172,181,107,176,177,246,161,194,2,120,187,57,32,176,142,143,101,249,206,226,165,
234,245,55,2,160,10,245,117,119,123,182,63,91,159,205,154,139,23,19,232,216,44,33,102,
51,44,251,209,223,98,137,19,204,224,78,235,97,221,23,132,209,24,155,153,14,0,59,132,
109,219,35,123,15,208,142,192,106,176,200,160,167,105,115,100,150,56,143,20,8,152,42,67,
139,180,99,15,23,123,15,31,222,31,19,14,245,20,200,108,119,38,251,219,55,103,147,195,
157,46,112,240,56,170,112,141,206,184,126,181,105,209,79,194,61,241,123,147,227,139,18,190,
1,228,15,172,125,151,0,157,241,111,107,242,63,184,90,181,176,69,175,199,133,105,144,152,
241,117,153,27,92,203,34,173,200,111,183,153,21,65,230,160,194,13,155,74,142,110,48,52,
151,41,162,136,100,17,136,120,248,209,249,197,81,108,220,122,7,243,83,55,111,210,225,133,
244,246,26,17,59,42,171,97,19,73,59,120,49,44,149,238,18,27,209,99,114,213,135,196,
125,54,107,38,205,119,45,67,22,5,57,195,24,97,70,20,93,142,40,186,46,99,86,185,
53,180,221,85,156,242,245,40,60,243,138,154,150,214,136,139,145,60,219,7,225,121,13,239,
255,154,70,176,64,173,127,120,116,87,40,189,222,124,194,4,222,178,96,108,129,158,197,41,
34,248,121,144,144,50,163,216,132,198,123,19,32,78,196,211,224,212,12,3,156,104,171,93,
51,212,84,35,189,128,189,64,232,179,222,48,240,98,44,199,42,36,148,59,33,229,84,163,
233,135,222,233,41,165,34,9,165,82,205,42,114,234,85,47,90,203,170,11,67,155,148,174,
142,117,44,172,27,67,172,31,151,202,163,173,222,252,147,167,98,110,233,183,47,30,81,108,
51,228,132,111,66,42,236,230,224,68,99,193,224,102,3,88,86,8,58,7,10,13,192,63,
140,117,111,210,81,227,83,123,140,1,111,117,28,53,189,41,135,137,149,128,42,208,42,9,
105,180,247,74,102,119,131,71,101,35,188,195,110,131,208,54,145,45,189,233,6,236,40,184,
104,12,82,30,48,228,153,111,40,210,18,96,59,204,62,135,153,93,12,167,88,10,185,231,
0,229,214,33,113,126,115,115,51,3,75,97,7,161,91,62,132,123,225,90,25,144,69,196,
91,250,245,218,102,191,9,121,216,88,87,0,96,132,60,241,148,135,141,49,196,84,214,54,
9,62,236,52,198,35,159,51,60,223,134,218,54,73,136,72,191,36,236,121,147,21,36,236,
71,15,48,191,37,218,240,16,224,104,151,160,230,46,109,96,86,179,2,13,245,223,104,194,
103,101,195,207,45,127,45,109,157,63,83,7,224,81,216,196,229,78,54,241,201,39,116,104,
237,212,132,51,199,165,128,20,158,28,62,246,196,173,121,239,240,9,29,168,27,115,146,45,
123,24,179,145,131,209,114,59,11,217,133,44,227,90,251,190,53,105,126,218,244,119,140,119,
11,119,65,67,46,141,235,200,42,254,248,176,82,200,219,84,57,151,58,197,34,234,238,87,
242,5,176,201,197,234,181,14,109,206,188,40,179,36,99,212,111,169,81,6,239,202,119,12,
22,119,237,157,222,255,209,227,209,49,0,99,221,94,224,109,228,191,255,2,191,38,204,157,
91,111,29,87,21,128,125,38,217,51,97,70,211,244,204,241,177,157,196,38,20,169,81,107,
137,7,74,196,43,41,73,85,9,169,82,46,36,34,145,104,114,92,90,98,171,177,149,166,
82,133,32,77,232,77,208,180,33,148,182,20,139,135,168,151,40,62,234,19,21,143,136,254,
0,196,11,175,252,24,214,117,239,181,246,156,180,13,60,208,81,198,206,241,229,120,102,246,
158,61,251,178,190,245,229,208,227,117,7,21,242,110,168,60,226,87,102,253,237,217,238,95,
205,56,78,43,126,237,208,111,132,236,181,198,57,60,235,125,95,153,155,51,221,44,222,126,
41,7,70,74,97,220,34,141,72,68,33,72,132,181,222,220,218,72,191,244,60,240,135,11,
204,178,37,254,112,28,249,195,197,197,28,193,16,46,68,229,3,129,56,12,156,21,26,224,
204,16,174,207,0,226,215,116,156,254,11,206,102,78,155,193,91,211,88,111,223,100,1,189,
177,8,143,145,63,28,143,152,235,98,225,108,93,197,71,8,154,83,37,80,159,190,68,249,
247,16,232,67,244,16,170,39,210,126,195,70,230,122,113,13,5,33,209,97,203,210,94,156,
39,177,16,36,130,127,145,183,250,56,161,125,155,151,224,168,228,82,240,94,243,227,140,241,
31,60,55,142,205,161,27,167,160,64,13,92,11,98,48,0,103,214,24,35,193,187,183,46,
113,118,176,33,14,145,120,183,178,161,23,124,68,162,18,70,186,20,136,200,133,17,106,132,
161,228,93,78,70,152,83,77,53,106,125,26,143,242,210,13,150,241,18,235,38,171,83,20,
215,201,66,222,34,77,66,23,146,16,79,141,9,24,145,137,211,197,170,11,198,227,131,72,
198,182,84,93,48,180,82,64,240,21,65,142,14,17,189,64,99,4,159,189,89,101,187,132,
234,129,122,55,106,132,215,167,113,2,233,242,249,63,69,218,112,101,113,140,197,90,107,27,
37,46,177,16,211,119,198,169,151,50,118,25,42,138,172,44,52,191,17,62,116,160,9,110,
168,165,130,43,11,129,122,181,250,130,201,130,220,16,72,5,196,33,236,116,166,69,73,30,
221,33,165,157,165,29,81,73,248,176,184,188,124,240,32,124,62,168,1,205,139,114,58,145,
155,132,16,34,29,195,92,123,129,77,193,75,100,11,70,16,79,45,87,250,89,162,1,10,
230,38,67,202,52,204,96,108,240,10,12,138,63,104,176,102,84,156,19,41,6,54,151,218,
93,100,123,48,0,135,112,46,80,88,21,87,151,38,104,186,47,177,7,199,84,227,88,183,
24,186,164,62,21,158,25,158,43,189,21,124,19,213,200,184,195,68,236,2,222,145,215,235,
120,150,59,20,160,0,79,190,171,168,252,181,72,178,10,197,191,201,253,122,236,225,31,32,
19,240,130,33,17,163,246,168,14,188,138,18,120,129,152,150,24,120,69,80,46,130,46,8,
202,114,113,76,15,219,88,32,69,162,200,26,142,117,195,190,21,77,51,23,234,164,229,33,
177,48,114,56,86,96,235,175,177,1,183,26,76,68,158,47,141,37,214,40,26,100,223,240,
163,198,169,45,24,234,16,47,14,180,212,71,78,99,185,159,155,190,171,4,230,73,218,222,
122,11,12,40,71,15,191,104,47,144,54,177,70,239,187,152,244,190,99,209,251,34,148,68,
59,41,191,49,249,61,102,124,133,150,141,16,205,148,238,94,214,45,184,67,210,34,77,93,
72,100,10,75,152,56,95,86,16,23,114,33,189,221,33,49,150,120,182,104,242,164,137,93,
71,10,194,51,4,194,162,235,17,44,58,102,250,93,113,206,197,87,188,125,217,107,120,38,
30,63,141,193,74,211,85,120,128,28,217,193,117,139,205,135,211,187,94,2,132,240,243,207,
231,231,1,77,158,135,246,140,247,17,95,1,105,177,56,14,69,59,84,5,167,221,144,152,
202,212,14,84,3,51,163,41,25,218,75,93,179,34,106,183,142,200,94,73,200,158,96,123,
3,114,155,14,203,136,101,193,150,34,116,26,205,78,105,98,170,90,162,246,26,248,64,184,
22,60,205,44,235,96,175,2,189,94,48,175,243,171,20,127,126,233,127,218,40,104,232,244,
105,188,65,111,61,7,81,141,116,149,55,254,170,135,189,57,57,113,226,196,107,175,141,238,
119,131,234,6,25,93,3,46,139,140,130,6,91,167,249,225,44,169,101,145,196,237,65,87,
11,19,60,81,107,200,99,65,68,19,27,235,213,251,184,123,224,188,163,145,164,20,3,45,
224,77,36,25,109,200,104,76,21,118,158,138,34,212,216,246,137,42,218,195,114,122,149,151,
190,62,27,101,126,157,34,44,55,189,254,38,104,105,167,128,166,95,253,197,73,168,255,159,
223,87,169,112,64,244,200,66,201,230,123,52,248,180,223,15,230,251,35,233,213,219,255,235,
226,118,46,204,225,247,246,239,167,177,87,238,251,238,239,243,49,8,24,151,208,184,130,115,
34,214,152,18,56,174,68,244,22,170,67,110,29,159,173,204,145,190,0,154,204,53,154,85,
186,47,42,69,78,90,81,194,152,80,67,190,223,236,123,247,67,125,217,15,115,31,248,4,
216,219,24,67,173,252,207,129,114,93,86,173,102,54,123,254,30,254,58,85,59,220,224,250,
28,121,116,122,122,122,100,97,250,254,54,38,95,131,22,121,178,249,212,217,211,207,189,51,
249,243,219,87,111,94,160,214,129,232,57,35,67,157,157,180,209,171,206,45,238,17,92,214,
85,103,217,77,193,150,81,99,213,67,85,32,210,173,170,71,58,55,41,112,126,242,131,102,
11,174,134,63,73,189,68,214,147,82,64,118,169,38,35,105,139,6,18,31,16,56,12,141,
234,8,124,97,247,156,196,33,37,215,53,239,8,83,238,141,115,195,41,205,103,172,41,208,
222,180,45,65,68,106,154,245,205,126,94,69,190,168,90,44,48,235,168,207,2,2,240,211,
179,98,105,20,95,211,115,120,65,95,91,138,95,95,107,51,16,83,80,67,32,12,76,252,
229,105,169,221,161,184,134,114,33,189,127,228,47,199,11,217,207,243,162,123,183,189,49,221,
184,56,229,13,58,64,87,158,58,54,121,155,16,76,211,236,207,6,123,157,157,160,246,235,
19,2,98,4,158,46,180,193,254,97,182,248,101,166,80,28,195,118,8,160,175,50,9,151,
7,213,42,81,72,196,202,173,140,56,229,112,200,200,55,104,232,22,236,140,165,230,128,114,
112,101,125,175,182,75,240,12,12,30,197,168,246,146,35,219,43,9,35,227,177,49,214,93,
9,67,228,159,161,240,23,196,229,74,130,93,40,66,99,119,210,145,96,55,6,231,51,41,
67,74,92,163,19,178,198,224,110,54,83,173,73,85,169,36,28,238,195,110,9,134,192,75,
174,181,27,227,76,69,170,32,169,226,73,173,133,131,230,26,193,224,48,94,141,81,134,169,
84,247,244,191,19,156,210,153,151,130,157,51,132,110,120,244,214,252,20,102,69,176,80,59,
78,95,119,221,50,204,145,207,119,45,231,72,232,28,238,222,123,141,3,232,58,125,13,159,
84,93,151,196,34,36,138,163,155,142,211,133,228,21,31,71,203,207,222,189,123,103,245,3,
150,198,109,192,24,240,208,225,195,115,151,255,125,105,221,206,201,96,236,101,207,93,159,203,
94,50,87,72,232,25,177,242,236,166,249,10,182,143,228,211,20,6,50,124,47,188,153,218,
161,24,10,124,198,48,206,42,100,76,29,69,112,192,123,205,37,166,174,231,169,181,120,124,
93,245,228,192,24,106,157,81,56,165,249,72,9,162,226,247,90,33,125,185,6,128,14,161,
198,33,61,112,108,45,241,117,152,230,40,198,50,167,101,85,173,202,195,68,122,50,140,172,
66,169,97,100,157,40,197,212,184,101,222,14,217,187,178,174,82,140,14,103,77,196,199,133,
26,161,124,88,71,33,113,11,49,236,211,147,159,14,137,55,216,85,39,237,82,55,147,159,
111,235,47,216,250,171,65,221,125,36,114,200,54,124,179,26,213,46,146,239,131,194,202,49,
8,102,123,253,245,109,72,238,13,254,240,29,170,203,183,79,221,124,242,201,39,215,142,222,
252,217,205,73,249,221,239,204,251,26,61,207,132,125,110,60,76,214,195,94,59,235,67,194,
195,61,150,175,99,28,99,138,176,211,44,76,228,121,171,100,230,167,72,4,71,109,70,21,
134,203,11,92,117,131,236,145,195,147,90,172,191,88,199,251,32,2,72,90,158,109,229,109,
178,213,44,185,172,73,103,16,252,93,166,205,26,87,128,70,115,241,208,52,99,35,53,147,
124,124,188,246,236,145,29,124,45,35,120,30,110,226,5,147,181,36,61,77,87,49,49,187,
214,128,13,33,51,171,99,235,30,150,101,105,17,91,33,231,165,200,120,58,72,78,52,138,
194,107,27,162,210,252,87,213,206,16,126,228,211,37,234,222,245,251,186,209,82,39,222,40,
172,146,63,185,115,134,116,246,83,228,243,160,95,241,194,139,135,97,242,251,242,229,223,194,
121,91,119,161,212,199,24,208,110,137,38,67,42,196,136,164,170,151,76,182,170,156,54,92,
60,112,133,83,3,13,10,251,47,68,163,102,33,245,49,53,239,209,168,89,87,33,85,127,
170,135,113,254,194,206,83,12,102,12,127,44,108,17,172,141,58,65,184,121,150,2,151,20,
33,253,100,170,209,6,167,118,73,79,146,116,182,87,115,236,155,42,187,102,65,188,198,130,
120,109,219,183,200,182,169,218,180,70,141,28,167,80,20,200,147,149,164,170,116,25,183,43,
201,216,84,101,109,100,149,203,158,181,164,41,49,83,73,143,139,44,77,124,57,11,120,54,
188,105,206,159,182,46,109,68,221,102,32,126,51,187,173,166,128,90,12,62,31,137,165,115,
201,32,28,215,55,54,118,246,195,228,233,218,244,236,206,123,208,127,184,117,234,216,100,243,
228,247,78,60,117,238,104,53,204,43,244,188,5,161,123,194,89,64,248,234,42,83,206,134,
56,232,169,243,156,185,89,156,130,203,203,100,153,25,71,125,164,129,29,131,1,145,226,119,
100,128,233,131,84,133,96,125,134,226,160,58,87,4,27,103,20,193,105,215,211,209,59,81,
210,207,121,223,166,164,161,113,26,202,58,225,163,166,74,87,14,143,206,244,150,166,31,22,
234,116,47,200,113,149,14,241,19,53,103,100,194,34,26,22,255,211,58,204,47,143,133,12,
149,77,33,21,188,183,92,85,180,108,54,104,202,178,31,49,150,231,125,232,191,238,101,74,
209,52,36,81,194,153,43,98,97,98,240,71,251,47,162,32,246,189,19,184,142,247,143,201,
245,181,135,97,237,236,218,201,227,187,51,29,253,48,213,54,105,96,235,126,3,171,69,97,
152,177,96,73,230,108,178,160,114,225,177,174,234,133,126,88,169,113,197,134,126,255,183,215,
61,166,190,174,52,198,182,254,69,204,176,8,149,13,198,113,52,91,224,164,189,85,221,7,
69,19,125,168,19,12,117,29,122,131,71,11,76,170,92,57,189,187,122,57,240,89,43,207,
240,178,201,104,66,44,115,227,25,102,7,160,190,44,123,91,173,2,216,50,162,77,94,250,
90,166,55,208,182,79,68,218,189,198,171,51,66,69,93,150,94,162,197,95,51,117,177,202,
171,191,197,210,197,245,233,27,144,231,11,31,208,215,127,62,121,229,247,223,152,92,57,186,
80,217,212,63,166,71,30,29,0,243,201,227,74,45,156,2,243,10,51,121,100,48,197,5,
153,249,165,224,67,196,221,243,59,36,91,99,146,116,218,248,108,235,61,45,36,51,142,29,
147,75,10,16,139,60,251,54,40,246,91,149,43,21,49,73,101,144,66,35,241,157,81,120,
181,243,9,81,177,85,73,215,218,195,207,162,182,201,132,213,153,160,15,73,94,68,243,3,
165,52,15,141,111,46,82,126,163,172,153,128,254,63,53,21,48,4,80,182,132,138,247,200,
244,209,119,30,7,139,52,140,1,104,9,243,218,15,254,254,151,151,95,222,47,11,227,205,
144,86,199,35,78,42,156,90,107,0,67,46,111,201,247,22,13,128,218,39,167,84,123,52,
220,44,130,125,4,185,158,108,79,158,82,152,224,243,34,248,71,143,9,200,15,22,100,171,
83,195,158,186,96,54,110,175,247,95,235,7,173,227,173,27,107,88,233,228,177,146,221,181,
74,242,19,13,251,142,65,193,78,200,90,230,80,130,149,60,55,41,120,39,197,195,101,162,
208,236,209,157,165,206,51,61,251,82,123,246,181,168,130,233,134,47,99,58,172,188,54,96,
84,195,130,74,156,71,99,158,17,28,121,149,221,18,225,231,115,239,238,108,252,250,149,238,
174,248,234,38,91,31,253,97,50,217,92,143,182,25,217,81,22,200,59,240,38,108,126,12,
218,146,210,125,174,164,149,0,124,218,126,235,137,104,23,88,218,135,96,17,145,68,150,199,
108,106,9,72,148,161,93,2,18,121,143,233,220,67,156,222,144,92,103,145,102,168,146,251,
182,8,30,80,202,29,186,241,150,22,159,86,207,202,218,147,6,133,25,146,105,91,91,67,
194,199,53,218,177,145,182,98,70,247,178,27,57,235,54,202,60,161,191,217,153,242,226,232,
163,219,59,27,231,234,141,233,14,135,126,172,159,122,252,177,203,39,104,201,76,105,198,38,
37,247,214,69,160,44,97,234,40,141,238,211,131,95,147,136,147,51,150,238,102,201,236,56,
198,117,90,170,152,218,67,128,150,29,136,42,12,160,193,129,183,114,121,50,2,167,117,154,
4,147,89,186,177,152,65,55,74,14,233,222,141,145,132,144,102,225,209,195,44,73,194,154,
86,38,36,28,34,3,192,77,140,105,153,233,87,103,33,35,185,254,170,178,35,55,73,58,
90,5,213,34,143,199,75,60,105,217,33,144,37,126,221,177,51,176,62,34,92,223,135,16,
98,62,149,120,167,11,23,214,242,124,77,173,134,154,201,0,38,54,180,10,183,73,75,48,
98,232,13,153,242,5,168,75,29,55,13,85,169,52,32,124,105,140,167,142,211,107,8,253,
145,196,19,145,59,84,178,82,155,89,32,126,25,192,230,9,96,220,92,82,176,14,18,90,
57,23,65,85,155,73,70,75,105,16,100,33,216,34,151,149,77,4,162,55,71,162,223,116,
108,97,192,42,47,224,182,124,146,171,42,41,37,158,189,15,67,174,86,46,203,158,1,5,
233,226,130,119,234,32,152,6,42,53,64,156,114,140,243,143,89,109,50,94,239,206,22,229,
104,156,123,117,189,0,84,24,143,233,107,171,31,63,52,221,207,175,206,95,189,178,118,13,
217,79,5,246,104,41,167,194,194,169,75,44,67,172,57,218,131,144,166,1,16,209,49,46,
32,64,252,46,240,175,69,162,18,13,111,159,67,64,97,214,75,109,143,116,194,67,103,58,
60,254,157,70,123,57,77,92,246,6,48,18,141,132,17,23,21,230,166,29,47,81,11,133,
139,4,112,146,122,57,42,249,158,94,46,123,217,22,227,133,58,62,189,117,103,186,170,209,
127,144,127,24,53,116,224,66,69,82,147,30,50,99,165,115,233,235,112,173,240,140,148,165,
70,172,53,12,60,189,89,12,50,233,222,224,11,239,109,147,58,204,164,242,116,67,215,129,
51,53,70,71,106,145,11,161,189,85,186,48,178,195,129,183,254,69,113,143,66,2,22,198,
218,35,86,136,227,239,108,239,211,80,196,173,79,255,56,153,172,197,172,70,86,79,10,189,
32,169,89,180,233,28,212,24,178,77,224,107,61,4,236,45,1,143,204,55,222,156,228,41,
119,228,130,243,223,233,213,48,116,107,40,108,127,157,63,12,242,71,95,72,34,178,50,56,
156,20,246,129,132,237,255,230,195,187,181,158,217,132,139,185,83,57,233,152,7,44,32,58,
19,209,40,78,23,224,8,70,94,142,233,100,152,112,198,223,83,146,153,152,215,202,249,221,
173,135,52,198,28,36,49,105,159,158,202,109,162,149,89,2,143,25,48,170,212,87,13,254,
132,77,138,140,30,175,90,196,174,33,92,136,197,166,213,189,91,148,11,241,200,79,94,63,
247,109,13,51,188,188,54,185,190,117,234,109,26,52,66,160,151,198,133,242,37,24,215,188,
47,98,11,238,178,38,217,20,44,36,73,79,35,243,148,206,37,3,84,171,60,25,134,140,
74,12,237,147,216,6,163,71,69,108,83,34,161,239,110,239,156,139,145,188,147,201,181,99,
136,106,52,70,23,42,170,216,160,123,238,87,207,69,169,89,110,145,34,61,224,237,3,40,
197,34,184,236,32,85,200,68,90,153,179,173,138,83,55,253,114,14,101,72,88,52,83,170,
66,70,28,160,125,184,120,0,16,184,3,2,28,124,48,222,158,70,93,232,75,87,110,78,
182,95,214,137,82,29,148,183,141,95,146,133,66,11,105,239,130,155,30,78,181,166,50,81,
250,161,55,153,151,162,250,103,11,212,162,3,53,105,180,130,229,164,123,44,110,217,100,240,
74,236,13,15,133,201,229,61,130,159,75,63,126,227,161,117,45,241,199,182,158,185,240,204,
214,181,239,167,18,198,210,30,71,154,32,204,206,253,221,147,182,246,14,193,195,52,77,150,
85,179,83,169,169,66,169,82,27,87,207,222,90,141,220,240,181,201,169,137,246,139,121,65,
17,203,96,209,193,122,120,39,225,206,38,64,82,41,250,89,137,28,123,48,248,168,175,86,
154,5,204,164,167,164,243,52,98,90,206,37,154,77,86,183,54,35,73,203,138,83,132,45,
9,184,60,160,106,80,218,80,13,42,226,153,165,91,15,127,34,207,205,7,183,142,29,218,
220,60,250,196,150,29,169,225,104,157,161,210,184,119,33,143,234,113,138,240,158,105,57,228,
171,43,177,34,245,232,54,190,190,49,244,64,39,136,72,113,202,122,204,46,29,251,250,153,
79,46,174,99,42,234,185,35,131,185,205,191,29,186,57,121,126,235,228,7,39,183,182,110,
180,30,119,24,138,193,177,211,147,184,71,218,158,25,228,115,82,52,86,97,22,209,222,247,
125,6,215,203,209,117,140,168,184,164,189,73,249,163,112,111,248,132,142,172,175,175,158,101,
162,23,96,180,163,143,189,250,234,249,243,147,83,160,254,116,17,69,169,60,244,148,186,16,
238,125,66,133,117,231,198,188,117,38,87,168,19,131,101,65,55,190,57,143,245,175,213,92,
172,124,51,117,90,54,142,54,188,189,189,241,236,153,211,135,72,91,7,120,221,63,207,28,
61,250,244,191,46,93,58,252,195,95,129,9,196,64,173,202,87,126,149,215,22,7,243,238,
64,225,89,25,146,166,159,149,218,10,6,91,240,171,91,41,237,220,160,200,149,175,65,167,
242,52,60,71,11,206,122,245,144,169,108,229,76,101,42,150,2,98,12,39,26,65,85,234,
163,220,61,3,185,188,223,223,55,87,48,65,51,249,236,179,207,158,254,233,201,39,46,108,
222,240,246,203,251,223,4,71,197,83,109,208,62,216,193,100,75,67,33,178,131,57,177,190,
98,87,191,6,235,235,190,65,179,184,82,177,245,53,8,72,190,162,151,3,117,145,66,32,
230,192,127,130,128,93,32,138,155,250,172,242,232,148,42,38,188,79,83,144,65,90,221,204,
93,204,196,180,148,104,12,158,46,57,151,21,217,212,78,223,89,221,153,126,88,104,202,158,
27,159,238,124,242,210,100,205,9,54,51,166,138,231,28,37,191,97,203,211,141,95,118,37,
163,160,19,200,97,84,151,226,222,204,66,169,203,110,5,254,173,180,251,124,213,195,91,70,
68,165,99,37,131,153,14,70,180,122,113,108,131,122,176,8,92,246,59,127,155,218,217,75,
195,184,186,230,201,230,249,200,36,150,17,163,78,153,120,141,225,181,179,42,201,227,27,245,
145,233,157,8,255,92,90,223,251,187,147,18,116,32,124,83,52,151,102,23,138,176,234,18,
47,18,92,176,182,243,4,112,25,241,105,196,99,179,55,192,70,23,64,233,32,246,206,21,
219,80,225,117,241,217,243,196,76,154,58,146,101,158,109,194,38,0,150,141,111,81,41,160,
61,74,132,225,244,150,56,51,111,222,156,232,18,180,214,33,127,138,251,58,2,117,225,252,
102,215,131,175,176,193,223,71,88,183,21,230,25,225,112,57,101,220,203,56,211,136,83,94,
98,2,229,133,0,98,172,87,244,212,80,164,75,106,81,205,52,70,177,105,72,118,39,158,
57,10,88,175,195,105,94,76,236,222,11,207,66,121,67,195,48,132,29,174,202,124,219,90,
50,187,105,190,210,121,9,206,220,96,129,46,247,144,230,149,125,5,236,192,217,47,211,14,
67,65,240,154,18,254,60,143,63,95,240,81,9,85,203,253,11,67,69,80,235,186,130,180,
50,113,216,188,225,186,193,62,88,30,88,193,125,121,216,202,65,192,209,114,9,199,131,106,
132,223,111,134,43,40,52,109,228,174,76,38,208,150,108,160,192,175,32,243,124,16,62,1,
37,188,172,86,215,131,43,16,254,135,181,136,143,106,234,200,223,214,101,101,45,161,4,230,
93,11,210,45,15,27,254,59,92,191,241,124,118,55,164,173,222,167,8,181,187,78,203,76,
29,47,11,73,140,40,49,250,83,29,73,124,187,254,86,164,5,97,19,128,184,173,165,43,
152,140,167,28,73,22,33,99,89,78,142,174,87,168,26,248,51,246,207,147,37,141,160,136,
249,70,173,168,220,215,219,185,3,247,127,228,199,183,96,11,25,140,108,197,168,46,134,72,
103,118,12,172,76,134,70,110,152,210,239,36,88,57,193,203,70,164,154,47,135,227,107,63,
67,151,218,191,178,116,171,35,6,86,190,189,189,106,48,236,203,85,38,214,54,89,12,43,
37,169,103,170,91,146,137,130,79,190,180,191,95,248,117,166,62,192,92,184,118,219,164,138,
225,222,220,146,67,107,63,186,156,165,33,175,255,95,224,242,131,51,190,118,226,110,31,76,
158,179,15,156,216,16,55,189,45,38,19,157,127,160,217,211,61,176,103,23,124,218,245,64,
185,107,215,127,0,198,34,228,157,205,143,28,197,25,198,103,70,219,93,171,30,70,171,153,
157,217,97,237,93,153,40,138,18,231,144,19,196,132,75,44,89,112,224,132,108,175,147,236,
37,114,68,16,172,240,34,99,86,206,129,216,134,128,148,144,200,194,17,70,193,4,137,32,
217,178,71,228,28,37,112,139,20,41,72,57,32,130,18,14,81,252,167,228,125,222,143,170,
183,170,123,237,160,40,18,31,5,229,221,217,89,143,187,187,222,174,174,143,247,247,60,255,
237,1,45,239,75,51,71,62,116,212,236,111,181,58,205,172,86,199,201,106,117,209,65,51,
159,118,52,51,195,118,38,126,109,94,171,38,93,35,30,172,228,181,152,211,206,171,111,155,
42,216,209,173,68,203,31,191,159,204,35,213,129,245,144,115,96,37,74,85,9,232,67,137,
128,158,51,148,60,159,29,181,115,122,108,103,102,159,244,194,113,241,161,36,50,210,115,204,
160,35,137,119,85,142,121,190,150,80,158,198,20,245,33,30,219,152,0,255,68,183,109,224,
137,138,213,179,158,9,29,69,85,64,186,18,199,119,31,124,48,121,119,110,206,80,243,125,
158,48,144,76,125,185,249,176,170,219,240,214,7,111,220,96,3,132,159,215,124,211,147,39,
49,254,97,155,64,138,113,43,13,160,233,19,105,176,188,138,205,63,44,229,57,47,44,246,
42,139,116,236,205,197,53,59,176,183,78,37,47,212,131,206,54,214,172,99,217,48,209,203,
167,73,154,140,153,155,193,70,133,98,21,41,19,50,181,25,4,27,71,112,246,60,18,45,
108,204,131,163,5,73,189,52,136,91,58,192,150,1,117,50,84,61,20,218,21,91,91,230,
222,10,168,83,45,189,98,18,124,60,11,74,143,141,10,53,167,143,43,166,28,81,101,108,
118,219,30,65,101,217,128,141,228,252,209,129,245,153,93,137,154,159,178,134,37,95,5,80,
167,94,122,196,121,156,125,57,84,140,154,41,249,140,114,81,185,14,35,109,93,11,113,237,
153,112,52,13,61,175,136,7,159,206,237,174,50,123,215,136,42,47,167,211,48,84,249,129,
147,39,133,85,102,195,80,102,149,67,146,217,101,72,159,165,74,213,126,172,31,119,126,252,
222,12,227,197,181,129,227,26,74,150,60,133,84,218,17,224,107,38,176,169,141,200,240,100,
64,75,2,3,248,238,160,1,6,238,20,232,35,70,154,124,180,1,115,84,156,6,188,106,
9,192,94,3,137,77,35,139,121,47,177,200,55,170,164,185,161,228,241,102,23,121,44,65,
25,185,90,38,74,5,191,150,68,206,184,155,220,247,6,33,113,245,67,45,21,4,48,15,
66,32,15,221,24,142,231,41,228,32,20,192,133,142,217,25,139,226,213,156,244,164,245,248,
60,135,128,116,233,27,188,79,196,245,38,160,114,1,203,15,29,226,86,210,186,233,117,33,
4,19,228,242,208,67,15,9,194,175,144,19,187,41,5,56,21,49,73,206,154,2,142,34,
151,77,112,239,94,21,204,20,25,42,201,141,106,214,122,253,43,156,76,141,4,100,75,66,
174,132,34,31,198,101,130,152,208,137,214,133,177,171,184,137,176,225,28,253,92,73,242,67,
104,70,124,218,6,157,202,6,221,83,83,206,187,31,198,126,158,232,199,27,219,214,43,210,
239,164,245,76,203,160,11,154,99,43,169,116,94,108,81,119,116,131,228,234,183,220,167,248,
115,212,31,57,82,243,200,163,86,187,218,190,233,182,115,99,224,30,2,54,190,148,16,105,
17,147,98,43,90,96,210,24,108,141,99,10,171,173,218,76,0,127,225,134,27,65,207,109,
228,253,148,209,143,88,100,18,234,249,170,157,231,123,187,107,123,123,222,80,73,93,109,252,
244,209,134,15,106,98,25,50,173,3,66,103,251,126,95,59,74,79,14,146,217,96,197,93,
182,101,203,240,128,205,124,47,176,246,76,47,232,246,35,95,101,156,50,26,16,15,67,156,
30,206,145,134,146,102,120,162,25,61,35,62,81,177,202,146,147,29,240,179,113,171,2,195,
186,19,87,246,9,120,63,198,229,89,143,24,225,11,231,3,172,129,155,98,226,63,234,198,
107,85,211,13,187,0,105,95,216,24,225,126,20,72,230,205,102,51,192,174,234,218,108,77,
120,254,60,84,223,183,38,229,209,145,74,26,157,96,93,76,129,208,152,145,43,134,135,152,
150,21,173,158,34,49,16,116,162,16,40,61,224,214,190,130,85,140,173,173,91,100,120,121,
117,7,223,241,249,223,79,35,4,68,49,202,145,35,71,78,159,59,113,226,196,49,43,99,
26,101,88,165,17,199,204,63,33,87,75,251,98,243,247,76,117,77,47,221,64,158,216,149,
23,22,83,107,191,180,35,169,111,244,253,182,65,127,224,157,93,50,71,187,166,244,186,147,
76,162,165,37,240,144,144,14,16,72,91,108,155,181,46,201,61,65,149,210,195,48,162,114,
40,142,224,54,116,189,172,2,142,196,92,140,124,198,22,87,111,46,174,46,182,183,88,13,
224,105,190,227,150,151,151,191,243,128,236,228,89,137,99,66,205,26,196,5,155,82,0,242,
215,116,241,62,79,69,26,186,180,166,142,150,174,213,0,190,115,92,131,223,94,142,203,69,
70,2,120,153,190,60,29,58,199,187,66,19,36,55,48,152,205,30,223,75,0,8,171,202,
192,104,64,132,85,191,151,221,26,168,104,80,169,4,72,175,36,148,48,149,9,64,193,153,
213,66,200,224,222,187,33,247,75,26,12,55,126,177,216,185,1,190,131,130,97,237,233,159,
124,20,94,173,15,220,115,207,61,159,207,230,141,181,101,45,30,111,227,246,223,137,142,177,
141,178,241,33,186,48,121,93,193,224,13,223,162,241,78,114,169,105,106,231,205,198,234,22,
152,195,43,93,90,107,211,115,87,138,33,60,67,207,44,185,32,35,79,47,185,128,103,202,
82,171,187,228,123,125,188,66,13,191,162,237,239,171,165,184,204,242,84,151,47,77,169,217,
158,35,21,132,243,149,221,55,255,249,247,219,183,111,79,115,137,174,233,234,23,179,216,116,
181,207,223,97,220,198,89,127,253,174,244,185,60,71,50,219,35,45,204,228,44,222,29,102,
153,249,132,237,143,21,35,217,157,55,14,176,160,52,212,4,105,12,88,131,161,228,146,27,
59,172,217,53,181,234,211,180,151,38,91,60,198,92,178,33,102,37,93,229,138,46,152,242,
240,105,165,236,9,219,197,221,27,211,201,92,211,153,102,250,245,203,86,48,223,60,73,132,
244,142,96,210,139,109,186,55,110,255,246,131,191,188,122,230,67,42,25,215,68,229,243,20,
242,24,152,199,117,20,18,86,196,40,137,110,128,158,147,88,228,59,0,217,84,38,145,211,
82,209,205,213,166,187,25,211,156,200,171,253,187,17,233,237,128,135,76,214,138,173,183,135,
152,135,66,35,43,52,209,166,148,185,122,75,26,147,232,30,58,239,92,71,113,120,190,186,
43,218,99,239,134,8,199,227,128,198,201,92,191,232,133,103,177,87,17,221,82,32,3,118,
249,149,127,124,116,226,54,202,255,26,96,46,212,48,42,12,185,247,76,53,72,113,40,61,
41,242,235,67,92,25,15,153,247,2,126,156,60,102,116,170,216,235,151,201,85,89,158,85,
102,86,58,168,242,190,185,131,22,237,32,71,239,248,11,113,117,36,118,218,137,152,111,75,
68,240,239,14,61,248,198,234,117,153,78,68,38,208,226,112,54,7,37,185,44,33,93,67,
118,131,90,138,218,153,76,245,38,179,66,180,229,115,24,204,188,100,185,117,107,113,67,135,
37,60,77,189,240,238,123,127,248,243,222,191,80,114,171,221,56,54,17,173,206,156,17,230,
82,233,60,211,24,83,79,110,4,113,159,42,236,33,219,226,65,193,237,202,248,189,21,217,
57,45,161,82,151,94,95,21,169,11,197,88,33,9,11,229,132,240,221,75,174,80,146,229,
207,220,53,158,85,170,36,190,28,142,204,158,72,86,33,50,47,175,150,128,92,171,140,115,
163,104,208,2,81,225,132,133,7,105,28,129,165,8,89,119,90,75,82,64,159,205,248,92,
147,12,110,43,167,176,30,22,142,93,124,23,79,254,15,227,156,82,243,193,92,240,241,58,
17,219,110,106,199,195,176,79,211,162,22,165,78,164,222,177,76,18,60,92,104,161,56,253,
134,236,105,92,101,46,62,131,86,78,234,32,39,10,211,102,99,241,56,207,93,136,67,167,
199,99,216,191,11,13,30,72,205,93,183,75,235,119,79,248,251,215,42,64,0,104,63,176,
253,60,83,139,29,59,124,109,34,62,38,83,248,100,140,242,125,27,108,136,168,138,11,214,
180,153,2,241,29,39,154,214,86,146,250,63,4,223,182,45,156,179,132,196,54,239,228,133,
139,135,255,205,197,69,30,71,223,84,13,84,147,156,132,172,178,73,101,42,45,248,89,139,
239,36,238,162,70,197,191,51,105,62,93,17,250,68,132,140,155,80,181,152,132,126,191,147,
72,114,254,126,161,42,144,193,220,97,211,251,46,135,176,143,33,113,164,159,139,30,183,160,
159,243,119,5,144,118,27,96,242,13,130,111,200,180,123,168,61,132,83,103,62,206,42,238,
216,246,112,150,5,93,124,130,120,120,70,174,149,209,204,198,146,79,120,197,31,219,122,88,
145,103,135,26,253,159,88,0,214,205,25,75,128,194,22,144,37,209,102,8,206,132,158,172,
237,179,130,241,77,11,38,30,233,113,71,214,251,214,39,40,174,79,151,131,102,237,224,169,
90,241,142,139,39,44,102,56,88,195,141,42,192,171,126,82,28,233,200,136,57,21,14,97,
170,245,4,195,182,190,139,68,107,52,222,243,112,81,104,160,179,138,31,152,133,223,32,104,
183,38,219,140,222,153,179,16,226,25,36,74,207,237,185,196,72,235,171,72,99,148,163,29,
180,35,205,11,67,57,231,229,210,155,189,232,38,187,63,195,210,168,27,239,177,234,114,194,
155,58,7,145,140,171,31,58,235,37,103,244,42,106,249,101,150,124,225,28,15,21,101,154,
115,141,130,41,57,185,226,94,79,68,157,76,116,198,124,65,164,1,127,226,58,55,7,202,
155,58,99,144,29,190,179,95,125,235,45,206,30,22,145,160,177,152,182,122,233,108,232,47,
132,76,239,19,87,187,113,63,179,24,98,160,126,22,227,170,82,153,207,153,0,179,120,180,
114,166,195,76,65,105,121,147,86,38,245,23,109,105,29,159,64,152,85,191,183,10,7,64,
221,123,233,245,189,243,103,98,246,50,189,221,232,181,85,224,102,218,150,186,95,183,95,239,
209,245,109,158,188,154,30,211,141,62,110,19,17,33,193,88,171,220,111,29,26,131,235,235,
170,105,82,187,39,10,59,73,90,166,55,69,93,155,237,154,135,72,94,170,152,13,180,189,
19,29,142,84,62,112,253,19,32,20,79,128,20,73,28,47,188,19,206,79,4,237,151,172,
34,54,124,189,169,56,232,169,235,136,19,89,83,120,255,236,153,176,50,148,61,188,145,5,
186,250,126,199,137,15,137,39,207,72,72,121,70,219,36,92,147,44,188,122,66,106,251,206,
212,112,147,87,239,102,159,162,172,178,173,100,181,74,209,49,91,237,247,76,24,206,138,17,
216,89,195,219,56,169,3,240,111,103,223,135,142,119,131,55,33,117,216,149,55,128,170,50,
35,67,191,249,149,89,112,162,89,107,101,112,88,54,60,12,134,244,128,30,226,17,65,79,
2,11,105,208,55,32,231,84,225,137,75,168,34,133,30,39,43,149,87,158,16,205,218,70,
9,34,209,115,164,199,80,35,55,54,125,69,67,207,98,135,128,178,208,134,190,126,109,113,
221,84,240,159,252,224,245,79,62,78,40,159,203,140,29,13,157,2,151,246,24,67,169,220,
224,211,89,220,36,115,141,154,181,47,183,59,254,64,229,80,40,236,49,129,153,195,163,45,
21,56,188,86,177,39,208,133,45,135,38,9,247,214,242,193,44,96,238,216,97,120,20,190,
202,27,42,247,40,238,66,231,187,70,60,253,142,17,17,211,191,3,105,236,210,97,79,122,
236,25,188,69,133,59,157,9,66,159,161,187,184,38,126,12,128,73,134,127,13,250,55,1,
171,115,164,124,241,239,207,231,82,1,2,251,21,223,119,116,12,113,125,123,107,81,107,106,
234,199,127,61,115,255,179,187,151,223,124,46,169,140,27,190,57,30,71,50,137,7,21,105,
247,19,85,27,108,213,121,152,242,20,6,176,48,123,125,210,147,199,110,54,69,193,25,85,
182,36,236,200,131,6,153,214,27,35,138,79,30,192,154,130,174,40,224,73,186,201,251,201,
2,213,185,234,86,34,198,158,201,39,68,2,50,182,101,76,57,205,189,22,67,39,118,105,
244,171,9,35,40,159,38,94,14,62,181,59,102,192,167,58,207,28,81,217,37,53,251,201,
37,165,102,111,236,220,90,88,118,223,139,203,223,126,174,188,174,24,168,39,195,212,73,35,
118,115,138,210,187,89,161,200,152,24,45,219,85,36,36,91,110,226,165,170,100,200,85,163,
42,231,102,110,121,170,182,60,146,245,107,69,188,247,157,197,106,203,124,221,63,148,211,237,
89,80,116,38,118,229,104,179,97,26,218,140,152,233,28,205,223,214,220,220,55,22,79,188,
110,215,241,185,239,221,126,112,248,225,159,206,69,133,9,85,153,208,107,58,167,244,45,170,
120,38,73,17,82,151,32,85,184,80,209,117,156,35,236,232,7,66,103,195,115,87,112,94,
139,57,164,53,205,38,85,75,101,190,52,183,28,220,229,185,82,133,50,137,216,1,123,33,
125,68,135,182,181,58,84,180,214,166,236,145,83,139,173,188,92,51,125,58,227,218,205,71,
202,194,162,218,181,163,126,254,215,118,237,206,125,112,225,194,35,163,204,123,144,167,12,122,
209,54,214,81,21,125,158,204,193,57,203,5,156,153,188,141,58,251,178,62,176,226,41,72,
155,146,199,149,211,194,232,183,123,199,125,109,115,171,28,2,170,108,54,26,47,91,212,181,
10,62,114,43,167,207,100,38,13,85,75,187,43,95,215,203,109,224,18,109,93,151,9,228,
137,18,225,165,134,185,135,141,127,174,156,241,98,241,131,23,45,185,236,145,75,103,119,51,
223,56,122,228,195,30,206,87,99,202,17,128,250,237,76,150,147,102,28,161,178,172,20,217,
115,216,171,14,48,166,87,214,124,142,203,218,72,229,189,251,242,58,119,51,136,29,193,152,
153,111,166,13,161,18,89,238,84,241,107,229,188,187,172,129,14,71,228,14,229,19,103,112,
49,241,1,187,62,63,56,247,112,233,65,185,206,189,71,175,61,122,245,164,229,182,93,254,
217,238,251,239,63,252,248,238,193,115,231,34,221,172,31,135,75,60,150,202,83,223,121,94,
112,255,15,172,134,56,245,117,18,109,37,176,93,90,179,58,137,181,108,114,144,124,108,179,
179,85,127,196,3,59,47,63,242,253,120,255,189,244,210,217,223,191,123,252,236,179,16,188,
227,255,116,5,72,125,172,99,13,202,246,39,61,161,206,118,14,213,62,200,93,90,53,41,
219,209,252,225,124,123,212,53,208,94,67,171,129,49,31,149,41,192,181,237,75,59,241,1,
118,241,228,222,222,222,227,83,234,31,166,68,164,113,149,206,98,2,64,77,253,63,217,16,
184,209,58,201,14,59,151,216,235,236,12,66,166,18,89,121,154,178,170,227,154,169,40,162,
133,12,111,142,178,70,165,144,82,65,113,59,201,59,103,129,25,103,213,99,3,185,215,5,
228,142,6,208,191,89,191,116,248,150,237,181,126,253,202,149,43,167,1,61,170,21,114,181,
62,41,4,93,43,55,67,76,49,228,57,81,223,124,242,162,116,219,115,118,200,165,37,114,
34,179,199,70,102,195,207,135,201,213,131,10,174,105,210,247,147,111,92,217,57,165,249,223,
164,177,182,123,150,18,7,127,117,113,107,235,71,128,232,8,107,173,0,153,19,226,26,42,
143,231,132,214,102,113,123,158,28,181,50,61,106,238,81,206,252,134,170,5,133,41,27,42,
118,179,74,99,47,95,95,188,246,148,205,238,78,61,177,251,252,195,151,70,45,110,121,18,
82,93,191,243,52,190,9,237,229,196,166,144,52,139,26,124,249,49,135,92,13,47,77,140,
36,100,124,18,226,4,41,136,56,52,16,190,71,213,88,249,181,3,215,14,199,228,253,139,
132,254,31,59,240,112,78,24,51,8,25,121,120,64,126,229,44,180,204,149,76,146,145,217,
218,149,235,196,179,9,108,212,108,244,222,166,133,118,206,216,219,144,0,64,27,57,14,219,
28,211,110,109,255,120,106,231,242,244,215,190,70,170,5,207,143,46,156,85,84,109,174,117,
51,30,181,214,170,42,212,231,91,253,84,107,67,172,204,14,173,124,186,114,93,48,66,226,
46,248,216,245,27,219,79,244,205,121,245,244,177,239,94,9,71,238,125,230,196,51,207,20,
123,12,67,15,245,114,32,177,245,46,3,183,235,198,146,202,225,7,102,154,179,33,195,160,
11,180,53,99,44,155,127,4,103,234,30,218,12,125,126,139,59,241,98,185,165,95,224,19,
216,122,121,113,45,193,83,148,175,186,28,246,246,102,227,76,241,146,228,87,104,128,136,204,
232,17,229,213,77,152,70,2,37,214,204,233,213,102,111,105,157,207,69,89,89,66,253,230,
19,119,91,87,153,98,170,109,36,101,110,214,121,218,148,62,32,107,119,226,117,177,96,158,
91,9,15,163,163,217,6,140,92,17,80,3,33,156,126,247,206,98,231,62,3,198,104,146,
184,116,254,252,243,23,60,106,140,255,10,228,119,130,243,27,105,229,83,173,201,33,155,43,
157,43,253,161,134,192,238,47,76,10,172,127,210,248,215,56,5,102,214,153,35,158,55,131,
204,178,60,212,131,140,23,246,204,112,114,249,43,161,97,157,182,168,221,51,176,217,97,189,
73,3,115,208,82,118,238,205,205,38,194,114,103,158,234,19,200,127,60,223,127,0,46,13,
20,159,76,202,71,226,125,220,147,212,217,88,168,23,207,176,91,252,107,248,39,65,175,46,
37,120,20,151,16,220,239,16,147,66,197,213,134,61,216,246,98,245,207,140,114,149,8,205,
129,220,252,210,233,161,223,108,190,145,160,186,203,191,252,227,249,243,217,54,10,21,253,204,
169,56,20,79,152,179,253,84,224,243,8,38,194,84,107,249,74,69,177,96,65,113,123,76,
191,2,197,157,30,34,247,221,67,132,143,215,168,35,237,153,229,17,199,7,26,137,143,191,
93,252,233,222,30,55,134,84,62,48,135,38,51,174,149,64,101,156,17,167,157,43,221,140,
215,248,150,108,147,71,99,170,83,230,132,153,197,29,243,209,44,241,89,146,21,48,24,220,
21,48,185,176,5,38,43,99,178,136,30,78,164,230,170,172,4,180,113,198,214,205,87,22,
77,115,169,231,13,124,253,14,4,246,148,244,230,100,133,177,196,242,202,30,130,181,156,45,
42,27,203,139,8,178,215,194,242,178,146,91,237,110,140,9,102,13,155,174,245,49,117,163,
147,130,227,243,6,98,1,17,195,179,194,13,9,146,90,101,28,169,215,156,226,39,88,84,
4,85,189,49,145,70,199,19,13,237,181,225,68,37,36,2,141,163,166,43,233,217,225,149,
177,114,207,240,88,151,203,98,216,81,211,75,215,164,107,51,177,131,43,22,114,35,13,145,
91,43,35,251,44,152,244,187,229,157,164,163,239,71,211,228,180,140,82,176,195,210,151,87,
201,4,89,142,250,190,197,97,151,145,247,67,83,221,241,28,177,151,30,82,83,169,112,167,
215,50,56,76,127,127,48,200,102,211,217,0,91,243,73,11,211,99,58,44,199,196,166,94,
63,77,184,163,74,120,60,145,207,110,249,15,0,220,27,212,157,219,107,28,215,29,199,119,
166,59,51,233,12,131,217,149,118,117,137,68,47,216,166,17,244,165,45,165,143,5,183,165,
125,75,108,231,193,134,18,175,28,112,178,4,47,187,14,214,83,188,178,90,66,41,212,184,
197,24,108,8,56,198,18,145,146,62,247,33,125,232,107,161,127,84,127,247,243,59,103,86,
78,250,216,181,143,100,201,186,204,57,103,230,92,126,231,251,253,125,190,191,226,115,30,119,
12,101,240,167,213,95,179,109,104,100,116,246,130,183,134,74,195,239,55,87,124,207,210,114,
72,163,19,248,92,215,112,242,26,152,107,152,68,96,245,249,23,108,16,228,129,153,134,215,
215,193,246,187,253,202,186,46,244,199,173,63,108,39,134,96,216,126,129,23,116,203,12,193,
107,206,86,140,134,224,52,235,170,25,132,31,155,29,179,119,235,179,201,82,220,193,187,202,
83,85,119,240,238,155,236,16,22,148,50,113,148,113,243,85,243,218,2,199,51,122,20,136,
69,0,195,157,90,92,245,58,208,53,60,64,50,244,150,153,114,173,94,147,57,242,147,197,
144,59,194,18,93,106,77,86,97,34,83,229,20,149,37,151,127,46,96,42,202,18,192,254,
90,122,248,115,142,221,18,194,88,124,103,36,177,27,225,138,22,198,224,186,1,67,174,191,
170,146,144,76,227,200,120,219,123,171,23,6,34,189,1,130,159,217,156,195,137,157,194,156,
196,4,79,245,41,210,120,205,106,203,91,2,17,8,210,130,33,29,72,216,18,20,51,186,
35,17,60,86,186,48,60,137,106,161,178,88,90,180,226,246,179,220,187,136,49,133,146,186,
255,200,48,7,225,79,117,22,155,147,248,13,171,212,182,185,203,169,229,189,143,184,22,1,
72,200,229,166,46,85,28,174,50,22,203,113,128,180,23,141,171,20,130,42,153,149,67,182,
220,140,249,46,96,176,133,171,71,255,45,22,244,15,183,224,52,6,96,88,134,70,92,244,
220,34,181,57,23,19,174,197,109,228,8,122,131,168,205,35,164,54,143,32,200,48,82,59,
52,88,56,141,47,189,60,18,11,177,149,202,239,184,25,43,145,161,155,177,200,163,108,126,
158,124,82,242,178,182,12,169,97,44,95,30,220,115,116,249,192,251,196,187,15,27,155,120,
103,0,169,21,233,135,216,135,145,130,140,202,126,66,55,195,223,29,244,214,14,201,103,187,
51,146,178,5,101,71,205,154,88,208,250,172,93,3,181,50,147,247,209,209,22,58,136,157,
139,88,178,132,155,66,32,143,178,121,234,210,53,10,242,72,158,120,84,171,242,252,95,144,
235,6,230,225,254,78,139,215,139,143,79,31,231,222,150,204,10,228,24,134,94,67,203,45,
9,180,219,150,137,190,156,9,105,125,135,193,224,80,117,12,107,130,221,86,202,14,214,24,
109,196,8,157,6,175,255,248,123,59,35,27,69,193,173,105,233,18,140,46,76,24,17,75,
146,46,151,91,87,185,75,22,153,75,254,252,188,8,199,247,16,21,221,193,186,212,100,173,
173,170,157,118,103,103,200,210,133,86,68,17,238,168,166,161,105,89,123,54,47,132,112,128,
150,98,180,25,230,180,186,163,21,183,114,23,177,142,148,233,9,29,153,240,6,126,250,136,
205,196,188,63,51,6,51,193,169,135,35,125,166,14,79,206,142,45,182,183,120,249,146,230,
30,199,30,192,91,146,172,211,80,143,181,42,196,23,170,156,221,212,33,6,153,23,58,245,
23,158,123,89,43,123,154,63,39,194,36,219,150,208,200,88,240,242,146,62,159,115,246,164,
210,89,138,21,253,68,142,226,176,225,167,237,36,222,137,100,155,108,71,36,241,12,125,55,
125,165,67,224,203,171,82,3,219,213,123,179,48,105,176,4,147,85,228,76,191,138,206,133,
66,170,224,46,196,69,51,104,146,225,27,45,249,118,240,156,139,113,26,252,180,57,249,103,
47,24,151,247,194,5,5,171,13,204,63,59,28,250,84,127,250,156,181,162,7,116,181,122,
172,19,209,124,49,191,205,245,209,64,107,174,217,219,10,119,58,147,11,244,85,206,225,123,
62,157,110,97,79,159,60,154,228,11,230,164,50,204,182,98,113,174,48,19,202,82,233,207,
90,216,3,173,62,232,11,3,246,59,147,231,25,210,91,180,150,194,227,197,217,222,23,58,
118,191,8,115,206,152,230,157,20,224,103,75,225,194,31,86,197,39,130,118,48,90,164,42,
251,85,242,80,198,127,8,245,54,24,214,201,209,217,235,37,187,184,158,219,169,210,139,214,
251,80,85,48,0,14,224,171,87,48,33,49,112,54,52,23,83,168,244,153,101,22,121,177,
16,13,91,165,32,247,206,25,79,17,231,195,55,103,127,229,39,133,174,16,44,213,191,6,
112,79,142,156,223,140,246,91,212,113,156,22,15,221,171,185,0,92,41,13,140,248,23,51,
250,2,245,141,191,110,245,74,9,56,74,108,9,87,214,61,11,7,139,45,206,78,0,224,
164,233,184,238,93,153,179,47,187,10,190,236,132,86,82,37,228,174,142,246,220,253,7,235,
205,56,189,183,245,53,158,47,193,51,87,147,159,19,118,213,4,172,165,202,101,106,232,240,
221,189,194,189,185,13,101,93,30,85,205,239,104,161,219,33,216,117,6,86,198,155,186,26,
252,224,228,244,249,68,115,51,44,62,254,105,226,100,108,59,78,70,204,33,147,143,197,192,
156,121,124,84,104,8,103,82,173,207,115,58,53,70,48,49,168,10,71,54,48,145,55,154,
87,225,243,56,236,214,61,113,234,193,24,155,97,59,105,237,149,242,215,103,147,63,20,8,
41,48,225,116,211,149,177,220,216,191,188,113,227,212,230,69,72,98,112,123,241,240,225,226,
81,98,13,89,31,131,250,101,45,151,245,22,242,3,211,135,52,88,87,90,186,120,175,167,
142,133,172,6,119,18,172,30,121,183,240,231,98,90,26,78,101,219,80,55,195,18,65,114,
12,219,249,66,136,14,15,82,194,78,136,198,71,56,87,41,94,125,141,133,245,39,111,191,
123,246,187,211,231,86,121,200,223,240,179,75,11,120,209,129,29,255,89,5,31,27,144,209,
19,166,163,53,151,201,198,171,67,60,129,131,125,68,241,161,147,151,193,203,189,223,36,247,
64,203,171,32,201,231,96,62,55,129,25,178,159,205,114,171,4,34,66,217,146,139,200,121,
129,180,169,226,244,192,254,192,29,191,0,193,183,4,191,165,226,201,205,99,203,195,114,253,
248,100,239,217,169,38,135,186,2,185,30,170,159,191,184,118,251,118,226,218,202,121,72,204,
123,53,115,46,34,237,204,121,65,14,73,70,198,54,151,142,187,165,170,253,159,85,46,65,
63,138,72,203,117,253,83,226,121,109,99,114,89,8,17,155,77,101,56,246,233,27,186,175,
205,168,117,120,93,2,46,184,15,167,211,99,89,55,223,157,126,231,175,179,143,23,139,59,
119,6,131,216,148,21,182,228,34,108,253,159,12,113,8,163,224,3,119,145,157,85,46,27,
12,181,97,210,172,121,170,201,113,38,55,71,134,242,73,100,170,200,72,225,231,163,20,245,
26,14,75,42,95,58,190,140,248,192,136,239,105,133,192,41,93,179,172,185,112,171,107,174,
145,209,248,27,95,102,2,74,224,244,82,248,118,61,62,123,254,20,208,131,18,100,232,247,
167,192,126,187,118,233,82,27,101,253,73,160,48,221,87,229,194,1,212,128,107,5,103,100,
201,242,34,50,119,37,103,198,214,34,134,255,145,40,92,162,61,207,12,162,32,3,72,56,
108,150,140,62,177,53,166,74,141,50,254,32,49,50,204,248,15,234,206,81,164,95,144,208,
242,162,162,101,6,116,80,64,52,241,116,20,142,25,236,160,40,124,162,244,38,152,97,35,
38,152,145,43,223,162,47,67,231,141,213,196,114,124,54,125,142,38,83,238,188,159,76,238,
126,253,229,100,190,184,119,255,126,27,167,181,164,227,180,134,203,160,225,188,59,241,243,3,
254,246,53,81,147,97,93,121,100,198,45,68,224,19,214,175,51,35,37,142,59,165,153,42,
125,55,152,6,50,6,198,132,45,135,40,70,141,145,33,116,166,208,181,62,178,92,215,93,
223,137,37,115,14,231,246,117,193,249,184,24,164,198,32,91,39,104,113,71,171,18,239,79,
88,122,69,35,56,149,82,124,91,26,71,224,66,143,162,133,114,64,19,51,10,9,158,72,
46,106,189,54,54,48,184,89,69,199,129,233,243,254,211,233,222,137,117,223,114,119,119,188,
156,223,191,111,98,127,217,53,15,6,137,224,95,141,152,98,198,244,61,195,194,164,196,20,
86,88,220,33,167,20,96,152,64,221,230,103,181,163,75,71,4,179,111,200,168,85,132,72,
123,158,185,157,175,61,197,117,151,155,230,220,31,17,171,83,49,121,212,174,2,27,192,229,
107,132,28,240,114,124,150,192,196,212,52,74,135,159,99,84,177,140,149,227,116,169,37,102,
69,133,89,45,175,57,189,28,237,213,240,209,195,156,173,240,118,4,253,0,82,235,49,168,
119,54,7,91,27,223,232,49,83,193,125,254,12,158,181,155,220,106,243,199,119,15,14,150,
255,250,231,61,11,66,197,162,251,245,128,61,75,68,247,80,109,152,168,10,92,11,163,125,
204,28,58,21,147,217,207,55,44,198,115,134,185,105,173,249,49,244,7,39,6,172,60,13,
27,156,16,169,209,7,43,86,218,175,210,130,37,121,153,139,72,73,79,121,252,26,211,79,
243,225,43,117,70,35,211,36,213,133,54,217,110,1,39,143,46,222,207,240,102,216,138,107,
6,51,3,0,30,67,149,101,67,223,240,27,102,164,7,167,242,205,167,175,52,244,246,213,
236,235,229,252,232,104,246,232,48,78,65,218,54,102,68,80,69,123,77,2,102,83,177,11,
111,182,18,111,203,88,102,7,206,205,89,235,191,68,227,75,50,106,18,253,194,247,215,112,
2,94,244,146,237,98,194,187,138,241,61,186,198,112,49,204,128,91,49,228,79,140,249,81,
22,76,145,90,250,124,202,65,81,175,83,84,57,232,140,36,59,31,36,217,197,24,103,73,
193,140,145,42,231,42,194,34,13,237,9,84,44,153,55,69,211,29,133,129,59,89,77,163,
40,124,36,89,27,70,162,100,183,158,17,37,59,71,16,159,78,191,216,6,241,153,108,16,
129,25,251,235,253,135,126,250,195,217,207,185,68,106,81,147,91,87,225,209,169,71,17,33,
55,139,137,113,117,161,95,91,99,254,12,104,254,74,74,150,69,12,27,73,27,231,246,216,
26,93,161,188,7,76,239,146,132,5,242,185,128,229,171,186,46,94,167,64,215,99,59,13,
81,146,12,189,212,244,154,146,56,15,131,179,144,227,20,74,203,101,83,148,160,250,194,133,
41,188,41,80,220,136,18,71,167,238,68,214,34,122,43,54,224,47,127,19,124,51,183,229,
147,189,207,167,31,156,233,93,119,245,157,191,76,150,159,21,50,69,51,168,105,67,251,88,
217,70,52,154,232,189,72,225,218,158,59,9,208,225,92,27,71,142,57,93,131,165,162,176,
142,254,47,142,94,233,199,153,163,103,197,64,158,32,52,47,116,244,40,115,47,44,115,28,
110,89,73,69,47,137,43,213,207,166,39,79,181,37,110,207,255,51,95,190,183,116,186,241,
161,200,117,177,1,80,114,155,141,196,253,77,79,39,124,11,7,198,114,183,226,200,178,84,
238,152,202,197,171,234,91,219,145,42,167,225,183,226,71,131,85,68,47,141,66,106,137,53,
246,77,35,85,191,121,116,253,236,211,137,212,125,255,250,123,71,15,230,87,230,215,99,201,
44,115,175,248,159,67,82,8,82,195,96,123,112,214,207,98,72,42,36,190,164,66,44,8,
121,172,150,234,140,246,98,48,72,181,218,18,183,236,170,67,125,237,117,74,95,157,205,191,
108,224,82,223,228,194,26,98,201,81,60,61,61,249,149,29,134,95,221,223,255,241,124,190,
12,213,27,145,117,178,38,169,245,136,69,216,35,145,99,87,60,153,110,48,40,42,19,206,
160,223,233,229,106,76,42,86,225,143,98,249,112,56,23,172,86,105,36,35,144,72,220,124,
240,177,76,102,194,126,26,74,213,54,191,187,253,155,119,254,168,85,123,247,171,91,111,253,
123,254,229,114,198,186,253,240,242,244,243,206,29,21,236,146,69,231,23,203,42,57,140,76,
252,30,47,128,203,22,65,168,68,182,49,29,31,94,126,162,23,179,191,62,63,188,123,45,
82,58,179,44,123,168,144,35,44,69,226,13,72,149,251,177,75,43,63,159,169,99,77,89,
198,32,39,31,28,99,129,163,168,156,89,233,44,97,185,63,215,135,123,199,150,254,125,62,
11,12,38,98,227,140,60,156,190,114,116,224,34,121,206,243,215,216,27,2,149,201,201,4,
75,47,164,239,200,6,29,143,42,225,52,153,6,117,96,178,229,173,174,108,249,195,55,14,
47,190,144,140,229,135,147,229,236,147,90,164,111,72,196,218,170,109,26,178,170,136,226,58,
225,100,185,235,139,37,140,69,19,55,47,81,146,28,47,138,113,54,132,180,97,166,141,92,
215,143,126,251,248,242,25,103,106,207,122,139,217,35,85,35,87,162,70,46,138,60,239,192,
159,170,42,197,198,84,169,101,193,137,169,195,32,225,86,255,231,42,170,229,144,204,146,52,
160,14,22,47,31,222,109,121,109,33,84,131,234,34,245,184,56,217,71,42,17,167,156,95,
254,125,178,120,30,155,125,188,124,41,149,28,219,10,201,158,120,252,62,19,19,183,44,38,
182,6,148,95,174,13,120,184,119,243,162,46,25,31,252,226,31,142,227,52,66,13,150,159,
114,229,204,174,138,78,1,170,224,212,119,65,36,47,86,79,103,170,85,45,109,91,171,65,
187,82,55,124,241,198,15,203,194,14,51,62,153,0,55,242,65,45,196,32,16,166,86,27,
65,200,229,210,17,135,4,59,44,154,232,56,91,74,255,120,232,33,209,231,211,203,38,46,
249,219,108,134,55,209,46,204,90,187,210,129,250,40,226,192,142,50,181,206,12,83,57,49,
111,94,68,30,143,162,235,110,201,211,100,45,41,206,78,111,44,183,246,24,170,24,22,239,
44,203,74,253,233,203,44,23,237,242,71,215,39,15,232,186,97,85,7,109,137,108,20,195,
116,247,225,95,109,147,229,41,24,242,92,91,21,253,103,150,30,140,20,124,14,206,232,55,
93,26,53,221,4,65,67,122,146,145,66,195,156,56,220,152,129,6,96,160,42,240,183,233,
120,95,53,215,191,159,128,0,176,221,13,124,32,144,30,246,123,160,161,236,33,182,4,148,
126,120,225,5,158,151,241,9,97,175,207,83,40,43,83,251,253,248,248,140,78,35,114,78,
196,221,131,181,70,6,178,90,15,208,160,167,37,79,53,186,229,185,26,221,225,112,232,2,
241,0,200,89,1,96,210,106,157,158,5,120,196,71,63,184,3,125,213,248,170,165,104,155,
254,121,159,104,225,212,115,128,154,92,232,66,145,158,226,207,160,240,37,7,71,152,117,132,
161,59,184,142,65,208,228,70,250,219,158,30,6,236,49,103,227,144,162,221,217,193,193,172,
101,74,18,52,46,209,135,214,155,245,22,229,169,67,252,73,88,80,170,58,136,133,212,173,
23,213,34,216,6,46,217,68,181,169,239,65,126,243,147,194,113,109,238,78,15,14,186,240,
171,166,163,135,101,77,44,235,97,69,112,118,230,85,112,51,47,72,245,240,25,5,212,120,
92,20,246,106,244,235,154,152,42,133,63,163,3,113,75,40,103,122,166,236,47,34,5,211,
84,9,152,166,40,59,96,154,178,114,64,245,210,141,135,58,0,172,0,213,120,1,105,227,
21,164,42,24,245,122,198,46,119,230,92,206,76,244,177,143,120,147,86,180,140,175,77,39,
249,255,71,109,167,159,182,241,245,95,0,188,31,220,157,77,143,28,71,25,199,187,91,83,
93,73,183,90,203,244,206,120,60,120,150,229,16,35,219,71,228,47,96,240,41,135,56,49,
82,164,88,72,236,34,17,9,199,222,149,35,132,194,75,100,95,34,33,108,163,5,5,203,
193,36,218,68,241,104,189,132,123,130,77,132,56,64,100,64,226,130,80,44,241,93,120,94,
171,158,170,158,197,57,51,114,239,238,236,174,237,174,170,174,215,231,247,252,255,79,231,63,
39,227,253,149,191,51,1,255,149,24,105,13,236,167,240,159,207,174,248,59,215,132,255,12,
60,231,74,103,153,200,122,210,210,33,96,79,123,177,190,255,65,198,50,9,240,201,206,114,
250,125,43,16,133,10,228,214,37,198,200,106,172,99,94,120,135,103,125,26,36,241,104,202,
210,246,97,15,112,112,38,222,61,32,160,200,248,1,31,186,49,31,240,161,179,132,15,69,
21,52,207,112,34,28,248,32,49,134,169,6,98,168,94,22,2,250,49,89,201,7,20,120,
6,138,124,103,55,93,87,128,99,61,234,185,172,67,64,105,221,24,103,132,170,0,246,48,
97,77,177,112,115,117,163,137,16,40,30,212,84,226,111,82,35,54,89,177,178,154,147,192,
76,197,107,131,146,79,25,4,162,36,33,22,186,63,186,198,8,72,182,18,169,109,5,109,
67,57,59,84,175,16,230,112,33,18,218,235,196,28,46,102,17,240,100,161,252,117,101,15,
111,152,50,60,4,43,25,11,80,78,83,18,20,207,152,42,187,174,231,176,133,238,143,225,
70,53,106,93,139,171,33,154,176,224,41,10,254,74,7,63,197,112,128,171,217,132,197,49,
157,215,34,125,71,85,143,7,248,112,227,93,191,192,107,130,41,13,232,82,2,40,30,58,
123,108,194,152,190,57,21,3,150,77,124,0,128,208,83,0,247,134,65,91,31,62,84,243,
31,99,2,228,85,16,79,108,34,42,129,240,48,15,129,142,90,229,236,149,129,2,138,120,
171,2,21,84,39,220,58,116,24,48,26,89,244,11,152,121,129,91,128,82,193,64,4,197,
131,71,137,66,231,10,24,34,29,101,114,49,138,22,115,123,70,53,205,34,133,128,68,236,
33,180,57,71,150,114,130,126,71,194,182,170,113,137,2,148,55,12,22,26,90,6,209,229,
249,49,210,46,197,199,8,174,6,141,102,224,94,80,135,10,13,127,60,222,155,39,199,14,
117,237,192,83,100,172,89,196,1,251,5,188,89,116,97,110,47,10,52,61,27,65,61,192,
234,4,148,154,33,177,102,84,99,99,146,83,9,159,66,225,73,233,168,8,178,79,21,151,
67,118,205,228,66,55,129,70,194,128,180,106,219,45,240,177,155,99,192,167,159,226,82,197,
218,49,76,141,159,145,197,41,207,91,234,21,251,14,22,108,157,87,205,72,180,145,49,11,
116,13,46,96,73,51,68,235,56,234,132,125,196,183,92,56,114,114,194,191,5,102,123,197,
2,230,112,76,168,193,224,86,129,78,37,241,170,213,115,7,182,123,132,142,18,248,146,106,
182,183,198,178,1,249,202,14,164,131,32,237,3,51,106,214,214,120,119,56,238,130,109,50,
116,146,129,122,31,20,22,190,143,28,98,24,55,110,28,94,10,73,183,255,252,251,147,175,
240,176,65,102,59,240,231,56,62,177,120,41,197,221,112,148,142,220,156,144,92,134,118,70,
56,17,163,246,212,251,146,51,134,50,205,164,150,136,22,197,127,42,90,101,91,25,16,9,
203,130,150,61,140,140,35,5,249,20,220,91,147,151,229,61,198,1,76,196,168,4,163,52,
1,35,149,162,42,219,143,197,212,110,249,228,237,189,91,80,180,99,179,227,170,231,191,206,
254,72,33,17,18,143,217,161,80,101,89,88,249,220,66,101,55,100,24,177,134,66,78,14,
15,28,34,190,2,59,49,92,73,187,138,209,80,129,63,194,150,35,38,46,1,180,196,230,
132,102,93,27,106,137,2,18,13,205,217,122,68,134,241,178,229,244,77,52,22,218,59,188,
20,134,159,247,126,248,186,139,71,126,25,32,26,124,227,163,139,188,106,115,58,14,107,13,
101,45,105,167,136,219,138,17,150,40,243,153,32,3,130,140,84,44,228,105,69,164,143,130,
151,104,46,130,80,38,144,138,48,4,229,101,12,148,113,120,193,128,114,12,2,111,199,106,
7,79,45,124,182,232,98,19,200,103,154,16,4,92,92,119,67,25,197,50,7,25,195,70,
88,60,134,6,229,76,128,17,40,103,3,201,111,13,155,12,85,188,157,34,50,145,190,42,
117,107,197,50,106,133,221,105,125,161,23,216,99,18,186,105,240,205,224,87,179,66,167,27,
22,83,96,192,210,76,233,26,55,145,97,5,5,58,77,175,248,244,9,42,200,49,187,212,
168,224,165,75,35,0,217,161,160,9,108,184,76,199,79,210,82,42,91,69,88,114,168,89,
168,153,186,128,165,66,193,224,102,36,84,173,139,95,124,119,36,178,137,191,133,33,131,112,
69,248,45,84,70,111,23,112,57,136,17,106,1,52,183,190,166,58,54,159,62,18,44,190,
226,207,9,202,73,219,124,163,80,168,104,85,136,201,123,227,42,208,178,18,48,240,254,53,
209,155,170,53,102,30,133,146,93,117,34,159,139,67,120,40,28,251,61,143,36,124,95,201,
150,28,127,62,230,107,52,129,182,95,83,183,110,77,126,87,98,149,77,146,197,184,200,92,
207,196,14,177,212,98,63,250,87,176,218,17,44,11,75,206,150,52,142,188,248,92,34,180,
195,170,207,214,57,218,168,130,230,202,182,185,136,180,15,58,201,65,185,190,11,140,36,126,
134,189,51,184,83,149,112,82,81,151,232,69,136,53,167,177,87,92,245,214,50,142,8,233,
73,220,47,32,174,66,122,174,209,112,129,206,229,113,46,195,133,112,23,132,191,199,236,102,
21,52,190,81,107,47,60,12,47,199,101,203,43,223,251,27,5,240,165,10,214,155,42,207,
62,175,50,249,22,2,17,27,102,71,232,185,136,17,158,142,50,84,234,196,58,30,190,215,
80,17,157,30,126,42,169,140,67,16,230,123,148,202,116,163,73,23,102,190,118,108,175,150,
143,129,180,113,26,31,33,39,109,8,81,12,187,247,6,245,213,98,31,152,98,239,255,234,
221,116,11,226,11,90,242,99,210,114,105,34,166,206,210,236,97,24,136,173,31,92,80,137,
119,235,12,224,169,7,188,86,200,46,51,16,38,111,71,94,148,118,233,121,93,92,160,244,
84,162,113,111,235,98,248,47,198,119,214,205,43,114,192,72,248,232,196,112,247,249,101,24,
10,30,63,222,249,67,174,14,63,49,233,80,216,85,160,106,16,9,46,155,82,229,240,116,
66,204,20,46,99,166,80,64,8,87,76,32,214,194,33,64,175,216,33,180,190,164,72,244,
158,186,80,198,113,106,93,153,111,118,177,95,69,126,32,198,93,166,2,54,49,108,24,118,
134,151,226,227,112,253,7,153,3,68,94,41,140,2,35,28,13,181,225,86,13,213,89,226,
175,157,78,88,68,187,89,165,147,99,117,53,237,229,172,68,187,51,188,101,19,229,101,27,
159,18,130,173,26,103,208,170,91,107,152,58,101,112,154,239,242,236,249,46,82,219,157,161,
184,227,154,67,3,62,83,78,107,233,101,98,145,154,219,251,205,114,25,166,215,237,23,46,
84,135,227,236,65,215,185,73,17,204,148,139,69,198,26,103,100,16,96,133,245,114,99,18,
135,117,21,54,168,224,192,213,165,92,107,88,183,152,138,109,154,149,130,165,230,82,47,18,
235,74,146,78,124,70,182,23,107,182,174,27,35,177,59,52,16,14,253,216,74,140,27,133,
195,110,154,120,236,77,167,103,212,205,22,53,151,53,80,252,159,4,191,108,3,203,28,46,
172,57,74,27,139,206,131,13,211,234,101,185,30,164,208,156,98,10,174,74,148,8,93,21,
215,183,137,193,162,204,64,92,219,2,117,139,12,174,19,155,77,169,117,19,58,169,40,147,
206,103,170,236,58,16,24,100,59,209,60,78,180,183,189,125,184,205,41,35,145,195,77,205,
82,216,53,101,51,49,41,212,208,168,25,245,142,5,126,108,153,115,108,124,219,102,130,70,
156,84,216,235,32,109,1,214,46,3,88,241,17,103,54,11,72,173,7,113,247,123,246,236,
217,207,226,112,30,134,240,180,59,25,10,188,141,106,255,158,218,198,115,234,22,182,73,25,
115,12,157,122,128,122,22,231,55,209,94,159,129,195,150,49,93,157,238,35,189,35,180,83,
72,231,87,68,202,251,68,244,206,42,247,139,236,67,42,67,77,109,64,34,124,212,22,172,
61,221,136,174,180,141,58,229,180,99,157,228,65,133,221,110,205,36,171,129,35,69,192,152,
221,151,73,58,216,215,193,134,85,1,99,29,204,173,109,9,14,234,75,13,9,45,99,59,
221,188,121,242,103,113,58,80,181,117,237,129,172,55,138,7,134,232,175,40,215,148,19,123,
0,98,228,64,180,10,134,87,180,253,197,67,191,76,69,209,251,100,49,96,105,97,215,72,
130,53,119,55,194,83,20,73,77,90,110,85,162,132,25,230,156,233,156,171,68,99,147,51,
133,52,201,110,104,239,110,252,70,197,219,62,181,213,76,13,155,204,202,71,32,85,86,19,
22,69,225,8,74,58,104,36,207,177,5,122,116,75,199,214,188,30,178,220,199,14,119,170,
108,77,219,89,87,85,56,154,232,121,202,216,251,224,210,131,184,101,253,253,119,246,30,253,
209,246,37,81,179,141,98,155,240,133,108,107,93,176,88,29,228,137,216,20,133,38,211,212,
102,98,84,68,135,4,244,226,211,12,77,120,202,133,77,13,62,28,242,70,75,43,70,90,
229,73,165,79,127,185,92,53,188,86,243,241,208,32,154,34,142,127,66,159,194,147,33,21,
221,108,195,132,128,193,89,188,32,15,28,91,66,22,15,100,79,192,25,179,45,39,47,55,
36,208,194,29,170,167,222,132,13,163,214,21,40,45,75,221,75,253,1,144,251,134,235,46,
55,212,18,236,37,46,107,67,221,250,250,214,238,99,171,57,137,47,228,26,145,15,214,139,
178,174,89,91,64,189,126,83,227,153,176,182,113,154,43,159,112,220,229,234,108,198,50,162,
221,85,176,229,54,8,106,37,41,193,122,208,134,31,189,178,248,54,95,51,209,116,95,161,
41,107,129,213,172,161,173,181,84,158,91,92,198,7,35,99,204,106,214,146,168,4,28,195,
201,171,147,13,128,100,142,243,98,177,32,195,42,205,25,104,84,144,93,246,90,97,147,169,
130,234,10,184,170,41,101,15,31,251,168,183,125,249,206,50,246,176,219,23,191,185,159,164,
10,164,130,132,38,131,47,206,113,177,77,57,71,24,71,74,228,190,65,26,221,227,101,44,
10,130,25,82,227,147,60,33,47,172,126,37,73,17,90,219,84,210,35,214,209,57,109,40,
189,53,89,200,12,36,130,93,80,8,142,100,81,105,58,110,178,214,81,132,110,0,119,14,
132,253,195,180,86,105,184,95,159,253,44,87,166,142,220,69,184,42,73,96,197,19,87,212,
138,226,180,31,231,11,24,39,241,29,78,30,122,182,224,98,130,44,26,49,244,68,48,7,
195,209,25,65,203,251,98,107,127,31,29,95,164,93,47,222,189,250,89,166,104,60,182,190,
181,210,110,24,146,112,200,80,50,184,44,253,18,254,211,169,119,57,155,143,43,58,202,175,
112,195,177,171,161,217,13,14,0,123,248,255,123,199,249,23,71,238,135,116,153,25,51,211,
34,44,62,24,52,45,23,102,168,94,67,190,68,78,87,86,52,74,65,175,26,88,87,72,
170,243,17,151,19,90,213,233,66,37,17,192,20,236,45,40,188,214,145,123,11,98,113,216,
150,216,166,152,210,218,218,220,80,61,203,130,186,45,195,170,25,223,181,61,40,143,244,16,
24,156,96,24,4,219,114,174,218,221,199,85,185,251,0,50,11,15,47,107,232,97,251,165,
151,126,254,163,55,242,150,84,173,250,105,163,122,135,137,196,188,65,119,67,226,73,69,145,
249,186,233,107,1,121,113,157,2,244,169,215,252,10,59,247,229,29,76,212,21,158,62,173,
69,170,51,193,105,131,168,119,196,138,245,56,101,128,236,70,210,42,66,55,210,30,81,252,
74,33,203,100,205,201,159,137,117,40,184,69,176,101,186,202,38,199,7,122,220,241,185,164,
184,29,64,16,27,238,166,135,213,231,12,192,226,217,62,181,223,193,243,247,177,143,201,223,
191,118,113,107,235,167,159,155,197,136,28,182,104,171,128,136,53,228,126,224,202,15,3,197,
216,50,189,103,57,191,248,106,122,190,65,178,197,32,158,153,82,0,8,110,102,241,101,109,
4,8,181,151,128,129,150,171,245,164,89,55,98,104,19,144,40,246,38,92,104,245,69,178,
99,18,145,49,73,97,170,83,178,108,160,19,27,190,101,211,156,236,251,54,21,94,134,14,
3,153,76,5,140,106,30,122,192,204,158,115,55,85,216,219,227,133,81,223,105,35,26,234,
76,20,159,56,193,139,145,131,75,119,222,127,249,253,251,122,232,112,235,39,207,125,117,251,
163,143,222,122,235,230,85,157,86,5,26,198,20,193,25,182,141,92,168,72,9,255,40,36,
38,8,162,140,154,215,242,101,16,187,102,14,219,55,44,63,222,147,67,0,145,216,248,3,
17,28,199,100,32,250,129,44,28,202,232,99,20,85,85,254,55,191,56,16,188,70,114,102,
85,5,219,111,128,48,186,231,251,100,200,28,238,18,222,68,225,234,3,61,74,120,245,251,
231,244,152,235,214,181,23,254,252,201,39,59,33,31,65,52,194,187,100,93,77,231,93,11,
115,77,20,80,159,246,170,11,206,146,225,74,119,227,0,210,247,145,245,198,66,79,123,202,
10,161,43,87,238,231,69,86,85,30,177,72,46,135,127,35,75,28,202,7,10,159,126,72,
213,79,77,85,70,189,188,32,184,174,217,9,181,53,0,232,103,39,186,94,181,168,79,156,
224,105,118,114,122,185,60,29,180,203,174,95,223,125,227,252,249,147,93,208,254,215,16,84,
204,102,36,73,109,120,52,228,66,141,230,193,220,150,207,118,129,231,180,24,247,145,108,165,
160,219,209,36,114,144,182,33,131,98,130,114,199,146,163,150,79,234,49,33,194,211,124,193,
83,180,37,145,129,119,14,151,191,84,198,245,197,23,47,92,120,237,199,215,94,219,222,177,
234,11,120,153,146,186,89,159,42,155,31,65,136,122,187,141,142,156,122,114,60,234,86,120,
105,58,155,204,96,20,97,87,241,214,33,229,210,114,215,146,142,211,139,130,53,93,2,146,
190,242,234,219,239,4,233,187,95,124,251,234,214,214,228,79,15,31,158,131,100,13,21,170,
238,225,154,250,161,166,191,95,209,177,83,134,185,210,220,195,42,85,12,151,219,205,22,225,
178,204,8,81,61,69,218,123,202,119,144,59,60,253,220,222,222,175,249,118,191,84,92,191,
242,249,149,215,127,59,223,53,105,3,120,205,76,218,128,107,92,122,130,145,11,231,251,193,
34,136,14,95,198,86,130,3,110,99,46,104,186,69,173,63,156,124,208,223,47,153,18,45,
174,94,57,119,251,198,131,237,93,92,86,194,112,235,84,172,60,79,48,176,48,122,99,68,
238,99,202,66,188,247,88,135,225,248,210,181,131,16,16,211,235,82,95,1,3,63,121,248,
141,7,244,213,57,128,72,119,254,250,230,119,119,137,115,70,189,107,34,255,103,54,225,192,
103,97,190,68,244,58,198,52,252,42,119,141,108,237,98,122,112,12,248,12,131,52,86,249,
26,193,224,62,86,235,169,15,15,159,61,169,51,228,199,31,95,219,158,235,107,131,85,188,
49,91,129,31,75,84,35,159,13,238,202,106,19,200,217,94,180,242,82,220,61,148,58,41,
139,46,46,172,70,88,50,130,202,227,129,59,208,57,252,161,251,150,222,179,127,231,114,243,
140,200,37,23,183,127,247,151,55,187,212,207,169,197,27,135,251,111,132,108,158,219,71,16,
163,203,233,80,81,85,71,152,75,196,220,16,31,60,19,204,47,38,14,11,181,61,251,178,
179,170,139,229,216,0,236,156,248,248,74,67,27,135,103,234,66,108,206,223,221,253,86,34,
245,6,37,201,105,95,236,110,140,254,131,76,238,188,15,15,174,39,145,200,162,92,49,6,
250,36,180,154,134,155,93,106,202,154,167,39,37,139,140,154,152,116,147,141,198,35,74,151,
142,40,49,160,56,239,186,52,181,4,95,85,32,38,163,68,231,169,83,18,113,12,110,55,
36,19,77,74,203,196,120,207,49,156,11,33,91,138,240,163,104,49,201,62,143,226,217,13,
150,142,9,124,195,62,195,218,78,128,134,90,219,8,132,178,29,97,234,166,149,27,183,42,
39,175,94,165,144,29,19,47,187,52,189,70,75,245,96,121,24,20,176,119,254,189,61,30,
167,38,218,27,11,96,201,55,250,145,18,247,12,233,240,135,86,184,13,121,175,128,130,138,
169,129,184,33,16,239,51,188,125,204,157,168,203,141,121,85,64,11,210,150,11,2,249,0,
85,214,189,52,74,143,245,174,122,201,86,1,27,223,207,195,79,55,56,163,37,87,195,198,
177,246,190,11,172,242,206,123,247,238,221,27,4,195,5,206,39,64,191,51,9,2,112,143,
163,9,22,173,132,204,8,184,90,6,231,203,81,71,170,237,240,105,99,180,176,73,63,155,
244,89,255,227,253,7,192,60,74,178,221,189,60,144,205,53,23,132,152,9,247,95,12,113,
253,5,63,52,139,118,28,179,22,240,203,133,230,32,108,42,88,175,18,219,34,100,177,41,
47,74,128,90,244,125,216,212,153,12,1,19,111,167,153,30,165,187,225,182,70,208,176,163,
49,85,4,102,27,140,55,49,51,32,102,7,192,235,76,17,180,159,249,254,162,122,244,90,
166,30,141,122,141,163,9,146,105,95,166,31,116,252,232,225,202,221,155,204,133,173,4,228,
118,25,173,95,252,159,188,254,11,194,24,236,157,77,111,220,198,25,128,185,131,29,210,32,
65,52,203,149,245,17,201,80,26,20,169,154,99,81,160,183,194,58,228,226,67,91,59,233,
177,69,179,253,2,116,112,176,232,161,151,214,92,25,69,14,6,228,40,135,22,146,128,20,
174,96,27,146,16,244,175,244,47,245,253,158,119,102,215,237,31,168,19,74,150,33,203,228,
112,56,156,121,231,121,159,247,127,208,240,179,255,70,195,111,149,52,188,179,33,111,4,221,
183,172,104,49,1,239,155,206,199,116,197,175,82,19,63,199,157,102,53,30,35,252,238,160,
15,92,206,244,169,22,55,235,126,141,8,105,217,212,171,22,44,15,183,63,135,159,167,50,
100,18,34,239,237,178,244,24,58,39,9,145,21,68,191,15,20,229,62,213,203,83,197,73,
131,144,205,132,240,41,224,126,106,138,189,144,209,177,198,3,98,18,181,176,238,131,204,17,
136,230,153,155,208,24,213,31,195,144,201,110,0,120,212,5,10,232,92,109,220,61,93,253,
91,121,247,67,229,221,137,191,79,126,101,57,173,208,82,169,220,104,128,59,83,94,184,30,
133,136,72,29,137,39,8,188,5,101,239,76,132,222,186,25,109,239,247,157,18,41,221,108,
80,95,107,77,123,108,219,219,92,172,17,202,123,1,153,173,188,59,238,177,30,236,100,16,
181,221,187,39,64,81,163,248,89,143,251,190,84,58,182,95,82,176,227,94,14,7,167,56,
112,64,102,149,78,131,140,53,238,135,96,248,21,38,20,18,134,107,160,189,27,13,143,226,
158,20,66,215,108,53,86,247,108,55,108,17,66,14,199,192,4,54,24,116,65,163,75,36,
248,33,224,237,135,186,81,172,140,123,82,124,94,25,223,190,20,219,44,170,2,85,234,72,
230,213,136,52,123,36,6,166,247,135,44,34,183,208,106,139,103,128,32,254,86,31,39,240,
187,128,123,4,120,97,4,239,195,7,204,11,23,252,5,235,8,76,137,152,154,30,28,194,
112,122,56,229,49,125,32,35,238,225,30,116,200,3,60,246,52,163,192,60,111,138,118,159,
36,255,239,203,229,51,34,216,247,57,25,130,220,204,28,2,198,250,185,184,29,1,97,51,
136,75,209,1,95,52,77,163,2,223,134,143,78,0,246,41,28,200,121,207,184,10,51,64,
177,129,119,119,153,4,102,95,2,222,57,192,185,43,137,162,215,162,247,196,14,180,85,115,
13,132,14,61,198,248,180,19,3,13,151,201,232,4,136,112,225,17,192,237,43,79,172,227,
211,165,240,54,208,190,111,237,94,172,150,95,99,231,119,199,131,4,176,179,236,152,133,211,
45,91,103,228,218,88,194,73,44,123,36,74,191,233,58,129,217,27,204,125,128,199,144,64,
118,156,79,79,169,66,200,148,42,66,52,92,108,33,176,86,35,200,190,29,218,182,209,114,
8,223,100,18,96,130,212,123,162,183,91,133,232,196,78,166,164,54,34,34,253,220,81,204,
173,65,233,203,83,217,23,98,127,6,10,226,130,42,167,217,79,229,45,14,19,39,62,136,
148,17,66,183,164,135,115,236,131,108,104,48,67,109,251,66,68,30,134,140,205,166,179,53,
238,60,195,124,104,168,2,22,123,102,192,99,239,89,236,186,241,87,17,222,232,163,178,88,
46,101,179,33,169,233,60,136,226,149,27,26,65,162,65,50,114,218,67,100,177,28,246,15,
225,164,162,34,242,8,151,3,49,63,85,52,140,156,189,27,8,242,30,206,13,54,80,97,
99,180,134,13,235,58,100,8,249,220,17,180,119,173,103,171,141,171,158,19,50,41,81,242,
96,123,72,110,19,203,197,6,117,241,221,150,198,219,134,182,107,209,116,65,213,55,167,220,
244,66,209,78,115,130,216,243,228,19,252,134,9,241,228,152,33,162,234,219,142,9,74,164,
166,215,112,114,122,165,116,65,144,121,225,201,183,183,245,0,140,218,174,249,189,187,147,87,
154,156,182,24,207,83,96,223,136,113,93,193,48,8,81,240,175,196,139,136,182,12,255,0,
78,111,138,73,217,117,192,137,63,67,17,162,183,173,20,142,158,184,80,61,24,219,103,136,
196,195,49,67,2,92,28,150,6,61,129,160,6,178,25,0,44,96,244,123,59,88,15,59,
185,81,234,115,113,126,110,233,113,242,57,132,156,242,14,69,94,115,134,50,42,8,214,100,
22,207,194,231,218,136,92,159,148,182,4,180,162,103,151,118,136,98,130,156,75,6,188,82,
60,158,168,127,60,182,232,80,180,91,217,36,38,218,251,65,133,197,214,35,111,79,76,84,
188,188,254,199,87,196,175,208,65,73,71,30,232,136,185,192,194,23,244,202,197,130,109,159,
148,154,132,167,58,178,13,111,25,250,16,225,165,137,150,236,90,33,111,188,8,76,45,198,
187,200,174,105,185,214,73,94,65,104,186,133,51,233,25,30,61,25,122,83,28,132,131,55,
202,179,9,222,109,217,251,111,238,110,53,16,178,252,241,183,171,127,45,129,92,143,152,209,
128,213,225,231,50,105,201,21,148,224,71,165,106,7,186,87,158,161,140,158,216,226,229,35,
235,118,37,45,189,51,225,80,3,61,10,115,28,116,4,212,44,35,26,10,225,12,191,179,
150,187,206,249,222,59,146,42,70,47,172,221,4,94,255,26,220,148,71,166,250,56,158,195,
189,193,211,159,203,38,94,46,1,76,103,175,247,168,19,187,169,94,155,175,224,212,154,212,
212,96,108,252,54,164,242,85,66,212,85,196,149,135,208,75,120,0,71,71,242,238,231,240,
241,38,127,172,252,191,53,120,21,47,94,26,240,213,82,230,219,129,214,151,183,87,31,219,
101,174,86,169,52,59,1,138,149,208,55,49,109,255,102,169,23,77,219,180,27,4,141,46,
36,199,228,112,50,40,247,194,174,234,133,167,187,76,215,0,213,8,250,186,203,185,106,181,
34,228,247,175,75,127,73,183,245,83,139,88,187,224,181,226,209,243,103,27,46,239,222,255,
210,178,13,126,182,122,185,114,57,169,56,135,173,230,240,160,180,98,200,205,16,22,69,14,
4,10,76,129,173,54,87,172,54,198,167,186,238,110,168,19,137,232,186,68,113,180,42,238,
108,59,75,215,200,21,205,157,45,226,221,87,41,90,52,40,243,43,220,175,140,175,171,191,
95,94,189,208,251,187,90,194,29,158,21,22,241,194,101,91,225,77,159,59,182,71,87,196,
86,190,174,125,167,138,54,67,117,57,98,25,189,164,35,27,139,29,91,42,105,149,252,226,
241,124,75,91,8,170,123,15,238,250,30,212,41,134,78,137,187,166,53,189,111,38,224,234,
213,229,226,206,58,250,233,233,233,106,230,227,34,29,179,207,189,99,159,243,118,129,12,36,
84,28,58,205,158,1,78,9,117,142,158,119,142,46,246,28,210,139,106,141,186,45,178,212,
68,46,95,114,209,137,125,118,74,89,243,140,210,155,204,49,206,53,231,41,228,149,13,139,
238,164,139,43,79,107,114,149,7,48,45,3,250,44,11,190,27,68,146,180,212,230,234,236,
101,87,192,205,107,205,212,18,26,158,23,196,222,164,110,202,5,89,85,9,245,41,0,16,
98,222,172,73,230,195,97,112,247,178,111,28,206,148,58,88,219,102,31,74,210,208,253,117,
239,18,229,121,16,123,239,113,108,238,184,52,131,22,123,78,181,99,217,31,199,192,51,177,
252,117,142,51,19,126,210,89,182,73,151,141,99,208,93,117,56,250,197,77,130,98,87,43,
55,14,227,90,154,141,157,132,220,27,26,151,215,195,38,112,183,181,252,79,170,205,136,177,
220,70,81,185,28,46,78,165,189,108,39,182,125,151,63,194,137,158,176,198,67,45,127,208,
38,134,192,71,120,211,158,38,53,95,150,58,155,197,212,107,111,94,69,231,69,2,139,107,
154,38,168,166,181,166,83,84,116,11,59,118,196,86,52,22,114,32,88,213,138,119,124,254,
230,86,65,144,139,139,63,45,191,56,205,40,212,150,95,222,30,161,66,64,131,39,245,60,
56,229,155,94,30,137,207,155,68,13,51,73,5,201,146,97,245,115,38,241,124,116,120,176,
47,111,156,109,150,103,112,136,137,238,214,203,34,215,134,246,42,117,27,8,237,141,240,25,
122,31,157,92,224,132,110,30,126,39,82,66,169,105,249,77,76,47,211,193,134,63,171,13,
5,171,117,170,65,160,19,214,23,191,133,96,143,172,40,78,151,203,51,31,199,50,169,132,
237,76,21,19,128,33,61,82,124,68,125,114,149,43,156,180,141,129,98,62,131,161,36,156,
124,170,111,72,152,90,240,212,95,218,112,169,131,111,58,87,188,137,254,29,123,40,101,29,
221,103,229,146,107,166,115,59,166,115,73,81,42,169,226,234,249,238,91,151,5,68,25,234,
61,146,186,124,201,219,4,254,109,203,12,75,39,146,175,32,43,225,220,104,220,179,229,18,
187,227,125,26,40,185,132,44,253,51,133,206,106,93,39,222,42,151,73,252,109,182,104,213,
129,115,3,119,107,153,57,41,37,33,193,175,105,173,43,236,109,195,19,189,73,182,105,181,
1,252,240,244,109,240,28,102,170,245,165,49,128,73,73,144,196,245,2,239,212,220,184,198,
85,182,150,187,135,46,186,108,254,129,27,83,19,201,58,48,117,49,182,24,85,18,176,105,
103,207,41,116,187,45,125,222,149,226,33,183,31,159,94,95,220,221,189,16,122,125,241,135,
206,48,3,62,33,17,194,226,209,18,177,23,185,87,211,237,217,148,70,46,195,41,99,151,
147,4,41,103,188,121,66,103,243,158,92,162,178,161,68,101,163,111,187,152,120,155,181,44,
32,135,198,82,32,201,253,152,2,73,82,215,105,237,80,88,62,120,190,141,205,159,118,77,
39,146,226,91,91,180,158,200,216,160,61,141,171,1,179,240,3,251,143,116,84,138,187,53,
228,142,216,221,229,3,88,245,3,164,38,115,181,181,204,46,78,190,190,126,219,106,52,246,
217,213,159,87,79,217,234,66,236,107,131,72,151,75,26,192,151,87,104,185,178,96,82,231,
230,18,99,195,238,240,156,120,188,197,149,112,98,95,189,102,92,199,145,140,109,205,117,172,
33,37,109,72,40,133,2,165,106,55,46,106,12,21,34,37,249,1,12,53,121,118,213,69,
231,125,152,171,99,236,206,26,189,19,143,118,69,185,118,148,147,2,195,58,132,1,65,50,
14,237,142,35,126,179,5,141,59,3,236,11,25,189,214,56,189,219,112,241,131,203,197,213,
35,254,234,163,113,241,205,23,227,175,62,25,48,102,21,131,29,217,138,78,118,222,29,155,
19,153,70,133,23,51,60,76,20,113,181,142,56,49,218,116,19,195,107,6,215,88,208,165,
57,251,152,192,209,224,176,198,58,22,144,175,223,62,182,215,30,113,131,68,142,98,121,107,
128,155,225,250,91,151,114,197,31,120,2,132,102,25,8,252,13,251,200,40,182,59,201,143,
44,157,48,92,31,189,62,126,43,147,134,79,110,126,248,77,203,89,114,181,48,136,60,213,
225,193,24,157,208,59,248,224,15,34,65,198,159,54,41,216,80,159,239,80,36,155,100,253,
163,137,206,0,28,50,22,180,9,239,194,62,235,178,188,44,79,51,149,153,194,223,15,176,
101,143,76,170,176,146,59,210,235,241,217,33,155,109,136,112,13,164,124,222,199,255,4,84,
186,169,78,159,60,169,174,229,37,114,252,209,252,248,211,210,16,235,126,229,16,38,54,20,
124,149,49,15,37,7,162,236,95,157,128,171,186,118,55,20,14,249,217,251,238,87,246,133,
198,58,255,246,251,71,31,104,176,115,121,246,211,31,125,255,219,113,244,40,179,195,104,115,
26,111,51,85,171,152,76,76,168,87,204,203,50,32,122,2,212,33,210,134,120,12,214,104,
213,189,127,126,254,189,135,186,39,54,214,127,92,141,163,114,149,14,42,140,229,66,168,196,
237,10,20,173,246,168,156,7,0,147,151,26,118,212,239,22,207,53,142,58,134,162,160,155,
111,128,16,215,83,226,162,67,168,92,53,76,231,152,229,239,40,152,197,176,153,229,219,252,
180,106,159,236,52,160,51,51,150,79,75,236,85,63,255,235,61,99,249,158,46,198,223,88,
75,108,4,242,68,144,87,122,89,251,84,109,106,150,188,178,4,136,90,99,157,63,22,8,
175,122,56,142,227,114,252,236,211,95,174,211,96,25,29,216,20,55,40,148,136,29,176,107,
84,9,189,128,236,30,190,247,187,240,122,34,200,195,120,116,180,26,23,11,109,85,61,66,
12,9,255,134,15,253,6,70,14,254,177,76,145,235,212,178,135,158,213,192,63,210,203,252,
238,213,241,151,106,45,249,201,56,62,123,255,43,127,127,163,37,93,251,16,121,86,236,174,
41,235,0,118,93,150,60,13,161,196,7,134,192,185,139,174,62,187,186,248,64,73,131,167,
207,198,241,204,86,220,73,217,154,85,32,245,165,248,66,182,192,137,117,86,41,197,247,32,
100,191,132,189,163,57,204,140,10,144,19,254,162,171,231,71,247,112,217,194,252,208,211,229,
101,134,172,181,5,178,150,225,247,153,137,185,201,42,60,22,83,88,127,212,107,101,212,242,
189,182,132,172,101,74,215,234,234,238,195,160,211,246,199,127,25,50,34,173,181,246,199,51,
132,201,88,88,227,138,155,76,244,145,52,114,5,145,182,33,35,33,88,230,135,35,210,178,
149,208,154,224,213,24,205,138,60,12,43,69,112,118,106,230,203,24,196,234,213,126,6,71,
71,62,148,144,233,23,240,212,240,181,232,248,50,156,58,227,236,15,227,32,189,246,4,225,
203,246,252,147,217,110,224,172,131,130,210,201,236,90,50,186,217,48,145,241,82,73,51,93,
29,125,120,99,231,136,24,18,225,72,128,62,33,29,53,53,33,78,37,246,27,188,180,9,
195,100,53,128,90,123,57,76,134,109,231,97,195,126,3,44,182,193,40,91,189,118,172,209,
227,206,3,87,25,24,54,60,232,14,184,27,29,108,248,33,30,243,225,139,72,114,215,234,
255,191,170,255,0,247,25,220,157,77,107,29,201,21,134,111,23,170,174,73,53,141,185,45,
93,121,100,89,200,6,15,4,145,109,152,197,108,18,194,120,225,69,176,51,16,18,173,70,
2,135,137,153,140,232,217,207,92,5,102,49,152,140,198,9,193,96,175,52,198,17,242,37,
139,44,243,35,178,202,34,219,252,149,156,143,58,85,231,84,183,253,3,34,104,125,97,228,
219,117,187,171,187,79,61,231,121,223,141,65,237,16,6,53,251,111,178,1,131,63,220,91,
255,78,137,119,127,151,3,84,50,223,115,0,253,95,203,95,92,143,203,212,156,112,139,146,
222,111,237,24,201,103,9,59,99,79,33,28,251,185,80,56,108,19,148,117,158,37,159,69,
100,123,115,6,123,218,22,236,233,125,196,158,56,209,105,155,66,135,33,39,16,188,140,64,
61,241,141,52,221,229,115,240,78,227,24,68,96,133,81,14,121,84,216,211,106,27,219,80,
23,51,152,211,79,64,255,188,255,190,92,192,52,229,180,143,148,19,243,67,100,53,162,150,
29,31,135,148,26,207,31,48,89,227,3,74,100,129,174,103,199,117,155,18,155,91,90,67,
72,224,107,187,236,69,214,179,196,30,62,138,67,194,31,64,149,184,77,145,72,32,194,44,
148,19,233,34,17,48,41,172,205,85,121,213,39,227,35,52,68,30,30,224,182,162,45,153,
47,69,196,36,37,233,38,240,124,29,36,108,18,138,25,13,46,105,225,75,195,87,78,143,
33,240,0,199,143,220,236,28,141,12,96,13,180,69,250,218,10,215,212,67,140,54,172,251,
245,104,126,196,136,240,100,185,60,148,151,249,76,193,88,127,31,71,150,90,226,70,89,219,
148,51,159,226,174,2,225,65,76,52,113,64,82,178,249,40,219,9,187,201,240,208,165,116,
114,16,137,66,213,120,137,116,19,124,2,124,9,161,38,242,61,56,220,112,217,22,166,40,
220,208,208,217,42,77,167,40,211,58,212,140,238,160,106,20,54,228,66,201,51,203,170,209,
67,149,215,254,76,37,155,95,156,158,114,96,251,42,109,20,216,78,129,209,92,185,197,235,
69,64,14,46,138,230,173,227,133,159,28,144,118,123,135,39,77,220,134,37,217,182,125,74,
33,38,136,1,247,67,154,48,169,76,146,122,131,201,207,137,102,64,88,67,150,112,54,222,
161,219,135,168,52,151,203,9,90,84,225,204,28,186,116,205,220,205,146,24,92,60,41,164,
211,110,2,83,100,55,47,55,47,175,202,73,62,10,212,132,102,206,164,134,141,58,192,152,
194,133,177,223,158,120,62,246,115,74,156,1,33,128,93,129,185,240,78,11,16,167,45,96,
157,182,16,242,199,219,56,166,158,213,243,11,95,92,145,115,234,18,232,180,69,244,67,226,
87,88,221,136,178,50,214,57,202,133,147,243,167,225,231,72,250,198,168,193,39,164,6,201,
200,9,159,228,140,191,220,220,127,81,34,50,78,126,197,42,206,195,125,173,227,92,109,23,
29,103,217,103,146,68,4,178,82,80,197,28,215,47,34,149,37,155,32,37,54,215,100,3,
63,149,213,115,80,144,212,105,80,66,223,227,4,229,211,243,7,114,66,88,99,108,73,101,
57,201,211,38,187,204,146,247,43,106,187,12,174,35,182,209,160,80,143,101,62,189,57,254,
226,132,65,46,102,207,188,119,90,11,226,108,199,186,212,151,90,14,32,34,69,42,26,136,
25,152,22,253,131,188,15,62,125,237,42,145,36,56,57,119,1,235,136,196,63,193,116,98,
128,58,163,209,187,159,217,167,241,203,91,117,214,124,82,113,36,153,32,39,151,187,28,79,
227,42,24,74,126,29,132,134,154,4,70,7,33,161,252,130,50,222,205,44,176,165,24,124,
140,179,70,250,233,198,13,241,249,147,48,81,226,6,107,109,102,94,195,71,52,180,243,66,
64,225,9,149,55,120,155,154,188,215,183,94,191,151,103,108,88,61,163,21,51,47,152,205,
172,211,195,171,118,153,124,114,81,81,185,182,5,146,77,39,40,58,138,44,196,13,97,67,
91,62,149,170,137,246,106,56,1,26,32,168,37,66,80,240,181,223,90,46,139,237,85,104,
40,145,74,33,17,213,107,41,232,147,235,247,50,153,26,56,184,154,54,175,87,138,172,253,
210,229,7,187,210,250,20,38,82,44,139,66,113,189,220,41,22,170,237,56,96,129,103,202,
54,21,210,182,204,123,168,34,27,23,132,124,245,104,185,92,32,255,163,156,159,164,245,163,
111,146,229,19,228,223,136,67,231,157,252,97,179,145,164,250,211,83,102,131,232,130,15,103,
123,169,222,232,92,230,9,62,208,71,73,181,142,169,18,152,151,180,241,149,71,120,236,128,
3,7,133,141,94,110,221,101,105,73,8,175,166,210,91,202,100,207,164,219,162,112,68,16,
168,120,3,54,128,161,96,211,201,180,156,69,223,167,112,250,62,39,195,148,238,255,29,77,
128,193,2,239,221,244,253,247,145,205,12,180,5,213,31,148,99,69,226,148,92,51,20,34,
236,50,109,105,85,185,183,26,189,106,161,191,141,148,83,14,119,35,28,198,211,198,172,47,
130,79,244,86,231,1,33,123,165,6,168,112,35,120,106,185,156,250,28,137,161,26,120,210,
204,90,46,5,81,93,62,42,66,215,56,142,23,193,41,15,89,213,115,138,63,224,52,220,
209,62,209,13,93,70,26,148,11,47,234,80,104,220,49,88,54,118,93,114,12,46,210,236,
43,245,3,126,74,227,81,81,9,43,203,126,66,19,137,190,145,168,41,110,58,197,181,81,
92,211,219,77,228,212,174,162,166,158,23,31,225,189,147,116,47,205,236,3,51,11,118,205,
76,37,206,59,31,108,5,70,39,236,20,212,175,53,239,62,165,48,43,163,186,193,166,186,
94,150,206,84,228,147,170,60,176,148,171,118,85,246,76,191,149,80,38,237,192,43,214,203,
108,79,152,99,170,112,68,6,37,174,221,252,118,115,37,163,242,223,241,151,99,30,151,109,
65,138,84,36,251,162,142,100,119,186,171,52,250,44,90,12,6,140,9,214,226,217,197,180,
170,29,149,71,145,14,19,116,255,13,189,238,51,138,178,195,133,177,234,44,93,104,135,65,
41,46,103,198,79,156,173,187,197,179,40,77,149,191,87,71,199,151,39,119,71,141,91,85,
200,149,132,179,195,195,151,75,233,146,11,189,10,158,116,24,54,186,222,152,178,130,215,71,
145,178,34,74,97,79,173,94,6,155,152,172,26,101,211,49,216,166,74,160,152,238,241,44,
12,53,133,101,126,104,43,54,171,28,133,66,101,137,172,146,239,210,69,171,184,82,119,205,
25,69,60,45,90,197,63,143,127,28,171,113,66,167,39,137,249,156,242,212,148,213,21,200,
160,109,42,108,192,229,248,96,90,214,214,229,71,231,131,226,126,66,213,73,92,74,163,69,
231,105,64,161,80,114,112,67,91,50,143,85,85,48,35,89,109,206,152,172,57,54,59,158,
109,165,43,236,181,248,144,62,237,170,113,83,44,227,230,49,60,64,93,229,30,138,159,143,
95,235,131,11,166,72,50,77,134,18,132,233,37,153,62,221,242,4,89,142,144,169,217,88,
238,216,143,163,6,146,216,182,168,33,44,57,31,125,5,64,198,138,205,158,248,103,131,28,
161,65,97,133,114,39,211,242,70,218,65,184,214,183,21,132,85,150,103,130,64,88,100,159,
12,65,155,14,41,141,91,166,127,52,212,182,36,148,132,1,132,17,28,136,117,43,240,208,
241,183,224,105,146,150,98,68,53,34,182,6,121,57,165,200,79,70,141,65,188,115,122,153,
37,150,34,123,185,9,99,62,45,31,30,210,17,159,22,51,130,18,215,35,90,184,168,152,
45,167,186,254,45,147,229,13,163,149,11,16,33,138,134,147,23,102,162,98,178,244,138,170,
90,61,212,1,215,89,6,35,2,65,142,8,98,132,166,203,97,103,244,183,248,127,198,71,
80,88,142,134,95,98,237,182,227,27,130,101,190,192,232,115,28,201,34,30,217,79,223,108,
238,189,120,37,19,228,191,254,1,125,37,125,223,233,85,134,182,68,140,96,96,178,158,241,
235,115,54,91,69,228,56,242,170,57,222,113,1,157,164,129,54,119,92,38,217,89,155,99,
206,132,207,196,197,212,232,88,106,234,141,210,56,85,207,24,170,221,187,235,212,50,39,218,
196,83,88,50,30,155,218,170,33,179,83,171,60,238,244,92,58,200,186,2,242,46,88,97,
67,136,171,79,15,173,105,160,9,59,66,79,173,206,124,199,207,162,173,61,190,251,236,72,
6,254,163,143,128,6,198,182,177,232,153,228,240,165,123,66,61,50,12,147,80,1,138,173,
241,201,222,87,193,63,37,8,139,175,245,110,198,53,182,176,22,171,66,37,89,166,43,143,
98,235,141,96,198,103,158,139,58,183,10,207,69,11,165,108,87,20,134,43,247,241,35,255,
136,211,88,90,131,162,13,255,168,229,213,3,247,84,48,215,37,222,190,85,106,20,32,121,
223,42,11,222,120,75,23,174,205,235,205,222,230,42,21,177,254,57,142,223,191,161,176,245,
204,15,233,59,59,243,88,41,172,47,174,204,243,160,230,139,154,190,232,187,198,116,41,105,
183,108,113,201,26,202,203,205,80,94,77,98,14,188,243,6,57,170,236,62,133,242,154,49,
44,22,227,94,126,89,165,99,170,209,75,100,98,221,75,148,87,149,139,129,42,125,77,125,
225,10,215,66,29,47,114,133,193,18,16,50,47,113,250,12,139,45,193,248,166,12,204,124,
113,104,251,42,69,132,115,241,249,250,232,155,231,71,155,227,116,196,255,97,252,248,223,95,
124,30,245,99,148,238,23,194,74,70,116,226,62,44,3,212,52,206,16,47,211,1,147,33,
152,3,189,154,57,128,78,79,35,138,148,110,216,129,232,244,24,207,96,144,5,116,148,20,
103,107,241,202,160,87,91,131,94,210,99,161,65,47,153,14,113,232,61,141,60,93,216,2,
21,224,136,183,163,6,220,219,208,73,185,131,25,53,123,48,186,184,13,105,75,247,32,71,
207,254,118,245,244,65,26,233,113,253,221,248,57,147,116,32,160,92,13,0,115,109,91,160,
85,45,126,207,9,67,202,149,79,174,152,78,41,78,24,236,242,19,176,203,25,176,203,130,
92,217,205,225,243,84,146,232,45,186,72,212,32,151,211,118,87,225,89,90,107,167,210,32,
23,187,139,210,125,137,220,203,149,166,75,42,67,46,82,97,2,94,112,15,170,162,5,173,
142,34,220,197,172,48,22,115,105,240,73,36,138,186,51,28,96,88,184,49,176,210,38,126,
118,253,38,119,55,158,159,243,232,2,42,199,233,246,134,94,142,149,147,137,122,197,11,247,
78,241,246,184,231,113,96,205,164,72,211,40,207,125,64,88,172,153,222,102,203,136,52,21,
183,232,53,201,108,168,137,137,224,56,88,115,141,175,171,0,19,36,76,227,78,69,40,200,
166,227,196,47,202,229,21,169,38,196,136,122,24,182,158,18,185,161,92,187,34,20,106,85,
70,17,222,9,56,98,64,209,230,51,42,75,207,159,113,229,128,17,115,67,226,166,212,168,
255,229,248,213,221,231,105,122,250,224,167,235,245,249,87,56,96,43,245,65,98,87,245,155,
228,13,164,104,120,250,6,12,142,34,244,100,104,172,65,104,172,17,107,155,48,207,49,9,
5,173,52,183,49,38,153,122,38,242,218,227,229,156,119,218,197,18,106,136,204,213,217,209,
133,18,213,86,169,110,150,205,146,143,253,66,134,105,54,235,250,193,203,227,251,63,19,43,
205,87,247,206,214,63,134,24,117,80,115,189,141,35,91,205,128,100,116,48,210,241,23,196,
230,23,189,216,252,154,232,203,164,91,138,8,69,248,60,81,211,185,119,7,224,202,1,24,
244,173,112,106,53,144,141,14,41,181,85,92,218,62,175,26,191,126,250,244,209,222,67,169,
190,159,93,172,31,1,105,180,238,42,125,159,0,116,149,174,143,242,228,139,174,111,40,186,
62,103,117,125,201,129,60,39,177,174,173,184,102,12,116,6,113,121,219,113,95,85,229,144,
90,34,111,18,224,38,158,57,161,36,46,31,23,208,237,228,147,245,159,214,159,20,208,141,
96,183,50,121,190,133,8,173,79,118,195,179,84,89,230,51,224,91,174,165,126,246,228,215,
217,118,55,126,252,233,5,12,242,133,166,137,244,161,239,38,57,235,213,115,131,183,173,52,
138,167,209,129,200,94,179,108,244,110,46,51,207,70,144,150,20,49,190,253,225,55,175,229,
174,236,119,39,255,129,65,18,43,221,77,182,210,153,62,95,63,121,102,112,250,144,156,123,
233,85,198,121,225,212,130,146,6,56,115,40,219,144,31,221,153,13,223,74,169,118,231,210,
229,108,251,245,135,155,209,179,191,35,27,233,92,245,170,52,109,20,42,64,112,58,195,195,
227,161,106,56,155,216,234,176,150,190,199,48,221,222,129,229,202,238,188,56,122,201,223,57,
184,177,88,123,19,64,110,147,211,99,152,6,129,59,3,70,154,184,36,175,121,231,124,82,
84,37,25,91,174,161,161,27,18,99,120,128,54,184,204,224,29,90,168,232,131,205,9,215,
178,0,150,90,159,157,125,23,170,17,171,26,70,163,106,164,41,166,183,119,164,137,79,28,
138,166,81,178,159,4,15,85,205,194,131,182,216,25,188,208,238,199,157,135,199,71,119,196,
148,180,190,88,127,125,162,85,118,128,148,132,218,107,25,106,72,205,198,21,24,200,79,39,
161,183,185,6,150,52,117,85,246,246,97,114,159,101,135,208,143,222,100,198,6,38,0,95,
221,101,212,105,22,89,102,194,239,117,215,85,78,252,28,4,83,134,139,146,205,197,238,85,
176,189,18,32,255,112,141,43,86,104,243,219,131,183,236,96,136,133,114,135,233,183,99,177,
180,55,249,240,65,65,183,54,211,222,213,18,185,234,134,217,59,205,13,59,241,131,234,16,
243,210,13,12,175,254,0,217,72,121,165,79,158,60,200,216,222,23,103,247,89,2,134,121,
227,59,72,185,193,34,37,72,13,10,185,71,55,164,91,146,125,71,15,5,30,219,95,113,
113,3,39,186,33,117,88,24,82,79,174,178,125,154,47,171,204,117,211,160,170,192,85,115,
210,92,191,202,241,165,139,61,204,132,39,213,27,133,171,119,197,234,150,115,231,22,90,185,
97,200,60,136,183,5,50,207,17,153,183,7,100,30,152,212,132,243,110,42,205,91,151,136,
188,190,74,8,103,114,175,252,110,249,54,114,239,85,33,203,78,116,200,251,96,82,223,97,
49,2,144,61,252,207,140,109,109,104,26,171,120,27,32,61,126,78,241,102,24,215,197,165,
194,212,14,134,78,92,120,252,66,43,163,155,53,184,245,183,231,112,56,201,119,159,24,215,
166,31,231,22,233,180,113,230,255,47,164,224,255,0,208,26,212,157,79,143,28,71,25,135,
167,75,219,93,73,55,45,107,122,119,188,94,103,151,141,44,136,156,61,147,35,146,137,76,
14,62,90,73,4,183,140,3,81,100,68,162,113,20,137,3,241,174,145,8,96,19,203,65,
200,114,246,16,217,86,14,222,5,9,137,43,159,0,145,15,193,71,225,253,255,190,85,51,
28,57,176,78,175,237,117,188,158,174,238,174,169,170,247,169,231,247,63,251,8,194,51,219,
54,61,145,39,33,49,215,135,107,158,136,186,117,131,201,207,224,128,21,142,109,251,171,103,
206,245,173,216,111,118,217,252,102,6,250,193,167,26,244,219,69,208,15,201,65,217,230,10,
99,233,89,7,234,42,168,148,211,198,85,28,54,98,142,15,28,243,68,24,13,238,138,159,
182,3,231,55,186,145,13,64,191,201,67,120,175,57,195,53,251,226,158,128,126,22,225,109,
160,223,66,64,63,164,231,50,46,237,117,188,66,230,107,113,153,246,174,242,50,95,199,166,
55,220,133,68,123,174,233,232,41,229,26,55,236,15,0,250,161,18,20,191,0,49,197,80,
188,213,3,209,34,156,126,193,230,40,132,253,246,45,42,248,185,131,125,127,99,197,212,119,
15,245,103,36,178,14,95,185,184,205,161,208,20,158,209,242,242,63,1,58,188,104,136,84,
22,247,206,185,97,131,19,198,63,98,54,98,194,178,25,49,146,64,248,65,145,142,75,178,
115,157,157,210,20,96,103,32,204,111,2,204,175,219,194,23,182,207,168,223,33,168,29,1,
43,91,80,182,56,88,192,240,210,237,7,62,46,249,27,29,188,194,139,118,176,248,139,82,
109,9,11,227,253,221,68,248,181,226,85,144,145,253,92,14,36,21,134,57,235,203,16,49,
28,8,72,132,79,19,228,22,195,210,68,131,175,59,227,118,225,14,139,128,216,71,2,165,
131,12,0,218,53,97,17,3,250,168,113,203,152,10,140,223,62,60,196,216,109,162,253,144,
80,36,217,26,18,136,64,250,193,217,168,57,238,169,67,31,179,37,91,189,132,241,91,92,
140,16,24,129,96,8,189,225,122,34,153,227,112,245,214,11,154,116,80,44,245,56,130,213,
107,164,38,165,64,112,64,21,240,69,206,233,13,98,72,152,189,13,191,68,145,17,237,86,
23,90,156,181,178,34,88,231,49,8,46,219,109,53,194,252,13,164,10,5,204,114,128,22,
66,112,148,153,191,61,36,48,119,241,113,192,223,95,172,43,152,6,191,157,218,99,240,239,
155,234,48,163,3,158,4,198,253,216,99,198,200,95,159,195,129,105,220,13,174,192,144,27,
12,78,191,175,130,8,165,134,58,113,138,107,63,236,108,13,28,200,13,168,35,124,149,60,
70,17,249,243,196,162,65,210,199,155,173,36,166,48,60,70,242,154,17,246,119,129,3,156,
45,254,142,176,191,145,36,54,254,129,168,25,62,243,90,147,188,102,14,183,55,237,177,122,
240,143,229,29,75,223,6,26,21,145,191,69,133,252,49,226,199,185,219,120,232,32,77,72,
180,164,35,55,30,81,88,73,135,211,25,25,241,27,90,242,0,200,98,27,156,25,172,252,
55,134,248,133,180,109,9,166,166,206,75,209,63,1,149,92,105,180,205,238,54,128,149,240,
188,122,71,118,210,79,109,154,185,252,209,82,202,81,122,80,127,208,103,70,52,105,177,204,
13,135,142,252,181,142,252,13,130,252,117,84,155,99,228,79,13,76,137,19,181,213,218,70,
31,253,36,97,231,152,156,13,8,200,108,3,226,183,252,24,219,83,108,149,146,140,203,86,
57,95,247,143,33,61,141,35,125,201,55,131,5,206,66,144,190,148,4,237,107,82,25,136,
221,56,38,133,230,44,34,250,46,224,103,24,187,92,64,162,42,226,34,2,218,204,75,118,
162,203,124,240,66,180,218,14,149,164,48,1,211,169,231,157,47,175,223,186,181,36,152,15,
109,82,202,195,25,196,39,208,148,0,193,190,163,190,157,101,198,157,9,220,147,14,107,150,
4,222,163,44,91,93,253,227,181,55,98,248,244,160,91,134,111,27,250,49,5,244,107,82,
168,79,72,126,252,212,139,130,71,195,75,237,114,61,185,253,66,55,43,126,250,225,114,59,
176,95,125,81,77,148,178,176,199,51,105,201,163,139,69,184,150,2,56,224,96,133,217,128,
109,206,63,36,129,88,199,197,141,197,86,55,241,64,187,30,115,137,44,157,83,126,13,43,
183,19,193,81,20,255,198,7,216,53,148,251,123,244,228,246,153,62,13,55,119,255,117,253,
181,101,170,244,221,177,216,207,175,124,212,208,88,137,32,214,205,56,140,236,53,28,170,190,
213,74,220,146,12,237,147,133,12,199,61,232,236,94,19,77,30,208,230,99,183,14,113,217,
169,240,133,114,249,154,191,247,60,92,229,106,165,40,85,43,61,209,213,180,158,27,45,129,
218,67,56,163,50,161,1,186,166,153,36,69,15,216,65,245,179,102,75,111,41,74,139,214,
9,140,241,118,98,108,224,171,135,61,2,146,219,8,151,74,131,208,153,246,182,126,72,115,
119,74,133,27,6,169,255,210,163,102,110,71,3,16,121,179,165,205,83,2,149,244,218,59,
43,14,98,178,211,215,159,25,1,113,191,89,8,208,214,128,218,105,208,168,223,192,229,141,
86,247,144,175,160,129,142,145,67,2,97,2,114,200,6,186,38,4,102,55,124,230,115,222,
75,128,216,158,165,168,170,218,137,116,89,99,109,73,15,150,35,130,78,29,221,155,46,73,
5,124,65,135,163,123,112,47,220,54,225,217,3,22,195,36,73,179,109,154,212,182,117,24,
92,78,102,239,44,188,77,185,130,52,215,18,197,131,186,195,42,204,131,160,103,138,160,57,
248,208,233,147,209,197,176,82,108,65,108,75,205,131,193,150,162,120,58,114,225,15,8,55,
242,170,100,104,12,233,108,205,143,21,214,7,198,152,163,58,48,194,166,24,223,165,144,65,
127,13,56,24,187,89,30,30,115,34,106,116,140,184,245,115,22,10,110,146,132,89,134,130,
20,26,157,224,12,11,38,43,179,94,57,222,215,49,141,214,231,50,32,25,193,190,110,13,
219,27,42,91,96,44,188,5,97,152,99,86,225,215,213,242,104,133,254,217,55,158,162,66,
117,17,18,104,3,248,247,205,187,1,196,250,4,54,63,252,253,97,129,254,177,85,172,87,
69,86,10,19,102,203,241,45,81,137,89,95,175,249,246,85,246,110,95,153,119,60,23,185,
232,138,171,75,97,159,241,236,209,88,172,95,241,176,111,39,171,184,229,117,91,165,47,227,
140,102,192,226,238,188,171,86,153,241,55,54,72,22,148,13,113,148,8,11,203,249,159,190,
251,220,245,87,143,30,221,92,198,254,20,191,81,212,97,65,41,8,230,202,173,105,198,100,
80,223,196,112,173,200,74,176,219,198,183,203,38,79,50,113,203,90,94,151,23,246,53,242,
231,205,214,231,154,98,35,63,68,175,27,4,108,209,171,173,131,15,66,74,93,87,1,128,
197,77,93,120,47,187,98,69,119,232,186,226,73,198,230,246,13,72,108,112,187,162,114,101,
104,86,157,61,62,93,126,89,71,138,171,169,221,163,169,73,73,148,228,97,236,213,40,211,
38,15,42,97,39,82,140,243,64,34,142,159,106,93,109,183,154,193,90,42,90,24,136,242,
181,203,108,120,107,37,120,175,12,108,177,156,222,32,28,204,214,85,196,11,176,126,69,114,
121,125,245,83,23,193,66,166,52,225,230,110,53,40,185,176,62,136,176,88,253,31,185,173,
157,16,21,104,216,114,230,181,63,133,178,47,141,8,229,142,34,92,249,49,144,235,55,197,
121,164,187,183,126,118,126,122,118,254,7,29,226,127,250,245,247,151,31,109,151,143,55,221,
165,83,229,35,10,140,86,142,154,34,207,193,241,114,137,224,158,84,224,105,221,195,23,0,
237,146,138,83,116,93,171,173,49,255,201,108,114,57,175,163,138,133,78,206,72,69,73,168,
38,84,145,112,197,178,25,5,77,108,55,160,137,2,122,145,172,139,14,84,164,134,242,151,
119,115,157,168,220,41,23,26,159,147,78,102,28,61,169,240,177,252,202,249,198,204,131,134,
9,189,17,161,47,206,110,191,253,249,11,125,35,252,231,106,185,18,40,84,242,114,115,155,
75,50,105,29,153,179,8,31,1,227,26,151,34,104,186,101,219,198,255,161,53,236,199,198,
236,77,157,213,25,141,219,177,208,21,245,172,181,78,174,109,11,240,166,85,215,94,87,179,
137,176,134,5,147,233,196,71,39,147,241,222,243,191,248,30,27,117,57,134,121,57,119,17,
107,199,228,191,157,116,196,65,155,69,112,44,70,0,51,201,251,22,202,15,157,190,252,234,
181,43,218,210,39,39,191,176,213,32,220,148,220,115,143,83,250,209,202,13,20,161,173,189,
136,226,112,64,61,5,142,42,57,137,68,245,125,9,98,93,242,88,91,1,180,186,162,188,
221,5,149,89,39,26,51,146,45,67,188,73,135,172,33,234,202,162,235,128,78,0,23,10,
240,159,176,176,93,248,49,51,45,114,120,243,225,161,125,208,34,79,151,232,152,232,16,46,
229,246,217,213,43,191,63,122,44,239,156,223,60,123,118,151,219,11,119,135,203,58,111,65,
110,10,34,43,249,218,169,84,138,213,54,116,249,133,131,134,238,54,44,134,126,133,81,78,
118,114,224,170,98,53,146,46,137,133,24,25,28,255,205,32,55,211,63,111,69,50,197,183,
107,208,28,201,128,4,115,9,26,214,164,15,173,120,202,188,64,33,43,0,51,214,199,37,
157,148,226,210,104,203,11,137,187,24,40,8,197,178,61,216,110,189,71,114,178,93,134,8,
119,149,240,60,57,63,186,119,239,198,75,55,206,68,17,181,122,251,163,7,230,66,36,240,
106,155,105,239,80,177,203,125,46,88,168,58,236,189,212,61,69,35,135,121,204,10,109,84,
227,170,50,229,12,83,228,12,155,13,92,161,13,205,3,87,168,107,83,56,139,136,37,216,
90,0,55,19,30,112,2,130,10,114,170,113,74,136,43,219,61,231,33,67,31,1,91,165,
36,211,26,131,192,22,218,96,187,81,240,6,13,247,229,179,231,247,143,100,15,216,234,215,
199,191,68,20,16,57,53,57,138,88,59,115,174,228,66,108,146,215,222,77,92,150,84,249,
225,125,180,130,8,29,39,161,48,38,184,104,209,223,235,152,96,42,49,193,84,116,162,41,
236,65,100,73,140,250,186,10,175,87,165,243,106,13,19,12,220,90,196,170,2,38,56,250,
150,143,113,136,152,32,76,92,9,11,82,44,138,242,86,113,207,49,16,107,140,179,53,18,
83,205,157,21,60,214,11,8,194,189,148,224,127,6,173,215,174,180,123,127,245,234,209,244,
88,250,211,191,252,245,33,133,16,211,129,4,218,118,31,82,192,125,0,17,108,222,185,152,
172,77,11,121,175,131,46,133,241,172,204,140,160,114,131,148,8,139,35,71,248,77,206,109,
204,105,95,199,139,155,205,120,86,132,131,114,187,30,112,103,33,211,241,11,81,225,21,71,
11,67,128,183,40,164,39,83,243,229,221,192,245,97,211,46,48,18,19,90,154,73,204,132,
228,37,241,121,189,178,109,244,223,238,43,50,45,238,79,94,62,159,189,41,29,225,59,239,
253,238,14,81,127,139,154,250,171,63,42,10,112,234,115,160,0,169,138,132,4,88,73,1,
182,22,43,220,198,88,185,104,24,212,230,49,8,168,219,32,54,115,201,79,77,253,41,229,
231,90,61,93,51,59,185,124,255,243,43,51,93,13,88,222,249,193,49,97,106,68,136,66,
100,50,157,200,130,0,189,150,128,61,148,225,9,160,151,215,0,189,38,218,43,155,141,128,
94,17,90,152,54,69,241,118,155,78,207,35,98,91,189,206,122,221,229,29,241,232,198,206,
235,39,150,96,178,245,198,27,223,81,236,112,97,136,157,210,119,139,72,223,41,255,137,74,
187,52,5,206,173,166,97,155,74,241,103,125,242,58,109,87,95,150,16,42,26,197,69,86,
175,227,133,135,72,227,185,2,111,235,199,239,53,39,70,227,29,47,223,63,62,190,94,55,
90,1,225,59,29,98,195,49,249,219,63,249,240,252,201,159,244,91,157,124,125,124,248,199,
85,176,215,73,80,108,173,33,110,211,6,162,82,234,54,69,39,29,146,96,11,89,213,90,
202,117,220,255,44,124,111,87,198,3,135,156,229,210,86,133,115,215,189,152,190,170,200,226,
253,229,87,47,140,105,251,228,242,175,74,22,111,202,17,185,105,35,99,190,6,137,85,184,
98,201,225,149,74,179,141,202,198,138,117,234,234,133,39,135,181,98,106,131,74,236,70,244,
14,238,153,204,238,197,206,211,15,62,176,243,122,235,238,234,238,177,228,201,246,49,79,182,
21,122,47,87,244,94,164,246,2,102,150,114,49,24,177,183,180,84,200,217,10,57,167,20,
180,248,36,88,36,35,171,209,19,39,159,26,49,163,227,177,43,191,61,58,83,154,111,121,
243,120,77,130,24,44,39,177,8,24,25,126,123,93,49,53,221,95,161,53,54,143,22,199,
177,114,200,197,164,12,142,236,29,153,228,11,57,155,107,96,210,211,211,175,30,243,91,0,
140,98,126,14,94,189,183,202,100,211,184,57,111,195,12,216,86,238,226,198,134,13,62,138,
208,251,217,45,82,203,204,244,78,217,115,5,95,104,224,239,253,249,117,9,96,129,50,194,
15,191,253,246,139,143,86,183,62,14,200,94,27,226,78,203,254,54,251,42,75,235,24,167,
62,149,246,24,166,118,211,45,92,132,84,12,49,105,54,188,182,167,233,242,57,208,0,59,
124,219,126,246,25,6,225,110,10,151,197,143,177,48,245,233,72,58,123,112,115,240,176,111,
136,22,144,27,68,112,63,217,207,88,155,12,11,232,153,187,70,179,244,5,228,15,52,232,
24,46,203,117,176,213,45,124,186,34,51,137,219,58,123,138,195,205,25,83,235,109,116,210,
240,48,61,158,149,110,114,255,175,56,96,141,4,86,123,10,195,148,202,5,186,50,234,76,
97,240,163,179,82,223,0,52,120,165,134,123,255,125,61,91,219,189,127,219,29,116,23,222,
7,106,174,3,181,223,252,96,127,126,225,0,9,51,100,42,80,234,52,43,170,138,51,197,
240,82,200,141,101,48,12,231,41,180,63,7,254,133,238,32,109,112,251,5,98,48,13,149,
141,61,60,168,251,168,156,212,107,82,211,119,103,207,127,3,28,38,67,105,247,150,75,40,
31,53,40,126,2,174,17,224,193,145,82,185,154,96,49,153,21,114,15,42,204,237,193,95,
153,24,112,233,32,27,54,3,48,136,71,187,6,13,206,210,48,73,183,103,208,224,188,134,
84,253,3,192,30,207,69,122,242,60,164,140,114,100,41,251,5,15,48,195,84,17,65,164,
240,64,83,8,68,199,193,20,191,235,56,107,14,160,225,247,187,0,9,14,0,9,206,25,
18,180,138,249,171,142,231,173,224,146,141,112,221,48,195,149,96,64,241,115,225,79,59,72,
1,86,57,173,30,211,249,82,116,8,206,139,92,214,77,228,96,149,179,58,183,63,8,211,
112,60,51,175,247,133,239,243,127,238,14,172,101,147,255,1,154,27,212,157,79,143,28,71,
25,135,167,75,83,221,86,183,90,73,247,78,175,119,237,93,217,145,136,179,248,26,204,29,
98,249,192,9,237,58,8,229,228,157,16,97,86,137,173,65,156,237,141,177,144,48,7,219,
66,65,100,5,194,32,219,90,91,226,202,23,225,198,33,159,133,247,127,189,85,51,1,174,
140,212,137,229,181,199,221,213,221,213,213,85,207,251,252,254,215,239,250,86,127,96,210,7,
46,254,227,23,188,76,83,130,199,199,110,109,132,232,141,148,139,74,179,219,233,204,158,95,
74,127,107,43,205,12,97,162,22,156,162,42,116,4,93,241,236,2,37,76,128,59,15,130,
7,7,246,253,161,92,176,223,146,85,229,193,195,137,152,114,154,178,53,83,34,245,163,71,
69,58,76,164,93,164,78,171,110,177,198,57,82,218,98,29,53,183,61,234,11,57,79,5,
64,121,47,216,241,220,38,58,9,142,0,197,13,231,211,105,225,119,177,128,189,90,112,132,
211,4,148,21,162,116,187,83,218,171,183,214,59,61,127,46,238,190,208,234,56,163,229,216,
84,22,35,232,242,145,4,149,214,29,187,251,196,63,134,176,159,100,105,118,232,198,13,100,
223,161,183,15,217,71,210,14,2,133,136,229,146,56,61,66,198,184,93,97,253,174,192,28,
211,21,44,208,198,80,213,43,12,251,77,14,145,51,159,223,202,115,126,136,203,165,102,212,
12,92,75,162,16,61,50,160,146,141,102,143,121,238,143,134,147,11,36,20,225,87,53,92,
90,61,10,254,42,90,222,129,201,119,64,176,128,1,141,116,4,157,176,127,116,76,8,94,
40,58,140,221,230,112,69,160,102,250,109,68,253,172,171,67,196,19,115,212,240,192,138,176,
85,160,23,13,92,58,162,125,13,170,243,171,162,250,139,116,222,1,81,62,217,176,5,135,
61,92,224,54,132,26,131,163,129,233,131,14,25,163,203,161,43,137,228,9,98,135,1,61,
255,48,183,64,116,126,196,246,33,5,131,253,141,38,31,140,176,163,184,13,100,87,28,6,
104,124,66,46,209,174,8,222,195,209,47,77,122,22,233,133,83,20,30,21,24,24,93,57,
42,235,67,114,207,27,68,240,252,208,193,64,5,45,30,29,214,42,207,123,138,32,157,97,
87,190,55,34,151,4,143,74,12,27,229,12,210,108,22,42,160,35,0,142,53,228,1,159,
29,82,87,154,112,39,238,163,78,13,126,234,130,178,130,27,176,243,193,234,211,150,42,112,
244,32,101,173,99,75,187,35,192,202,206,244,222,61,122,126,136,230,190,203,30,227,131,53,
87,241,198,241,237,67,82,194,32,81,166,77,85,53,209,151,35,225,12,40,234,33,82,41,
85,223,187,241,111,72,105,44,112,23,245,32,143,128,217,197,58,112,228,93,160,8,86,188,
108,197,210,151,133,152,106,37,75,2,48,183,9,86,74,39,43,36,80,233,16,110,149,32,
249,190,180,144,128,217,184,4,236,209,30,231,229,245,172,218,9,132,25,106,237,181,252,42,
82,142,41,189,89,116,121,85,3,36,128,98,80,108,16,152,175,240,11,246,165,53,107,48,
150,128,127,176,237,142,2,33,196,228,241,251,161,245,6,135,223,91,148,30,63,244,11,180,
180,10,5,145,132,36,77,212,82,117,131,254,102,84,23,93,149,73,34,148,91,17,92,20,
40,89,67,176,59,228,84,83,218,130,195,18,53,82,214,73,224,4,85,188,244,206,76,174,
195,245,176,86,62,60,197,113,208,220,199,91,77,138,175,171,118,148,63,177,44,230,163,219,
183,63,26,192,209,58,44,210,70,169,145,4,202,197,208,166,153,150,106,195,162,130,190,199,
144,204,162,105,215,243,63,121,94,83,76,115,92,220,230,50,47,205,5,87,51,172,37,195,
91,1,27,145,107,132,118,52,215,124,58,174,222,66,23,241,177,56,185,206,3,207,170,30,
219,157,39,159,152,141,247,139,229,146,95,61,211,150,127,22,11,34,176,164,198,38,250,2,
95,65,145,26,151,7,199,139,96,181,98,142,196,11,210,176,23,142,2,198,173,115,238,4,
153,238,87,202,108,182,1,117,28,88,140,198,12,93,207,164,248,48,242,170,221,144,162,62,
105,135,121,1,143,215,172,113,123,87,199,37,103,39,47,141,217,188,246,254,251,203,152,199,
218,100,165,184,169,70,83,108,66,169,12,174,77,164,133,173,127,17,72,136,224,35,84,0,
160,149,128,102,44,241,166,51,121,157,4,182,18,46,56,103,137,33,85,105,102,194,186,242,
34,117,169,127,35,31,89,218,198,237,239,168,220,254,77,122,140,125,116,109,121,243,104,193,
122,63,120,106,240,214,172,229,33,230,116,152,254,131,116,16,220,63,227,208,160,214,210,91,
152,124,70,22,146,108,124,128,50,207,228,41,43,144,106,26,50,207,237,253,171,210,148,152,
160,120,100,144,13,139,184,200,104,90,99,51,73,168,166,35,246,90,214,157,154,211,45,167,
6,41,183,126,210,7,193,221,175,79,12,4,59,186,121,124,239,227,50,79,57,248,180,178,
24,98,233,57,161,21,119,205,79,247,196,222,168,17,151,184,128,215,70,125,59,151,75,147,
22,56,106,90,153,133,146,46,24,155,234,125,138,39,181,6,247,36,60,50,123,142,36,111,
137,83,103,40,145,115,70,187,68,205,118,249,161,139,59,103,144,97,35,174,166,10,39,200,
219,246,142,246,191,111,32,248,80,3,66,63,94,30,82,201,4,111,244,145,172,195,16,102,
28,207,179,102,7,201,115,10,27,23,246,232,112,107,167,184,147,92,88,212,173,113,133,67,
254,214,238,38,45,4,195,34,222,61,40,129,53,147,5,89,26,81,139,135,85,239,116,28,
182,34,70,138,90,227,185,178,91,116,13,104,187,33,179,210,49,231,210,202,248,201,3,71,
240,159,109,6,4,117,211,135,237,51,140,135,212,215,138,135,255,74,202,54,144,24,224,117,
9,186,54,255,182,99,147,226,21,63,101,115,40,197,181,146,15,107,116,183,82,147,211,149,
57,86,168,252,26,81,130,164,174,35,222,170,223,64,11,166,105,113,33,32,52,91,80,203,
20,5,198,180,25,45,171,95,76,152,144,124,71,93,156,157,222,49,112,92,205,234,52,140,
163,180,197,221,175,160,63,209,249,247,95,3,85,242,225,169,39,5,93,254,104,43,14,55,
220,102,46,96,45,52,78,148,104,242,47,11,244,240,30,167,36,152,116,54,59,65,161,60,
192,70,36,160,254,94,244,173,132,55,117,231,50,219,132,193,172,53,107,84,47,201,206,213,
241,170,161,205,189,32,247,245,186,63,208,218,235,130,188,45,124,245,234,181,145,128,79,87,
159,30,46,87,203,129,94,95,54,68,179,162,44,5,174,119,106,34,93,231,230,183,183,144,
94,36,155,38,37,113,217,60,97,229,88,193,16,189,148,52,72,23,150,32,75,251,165,171,
80,203,28,158,46,44,50,114,83,242,7,95,191,27,138,193,36,61,93,231,203,97,187,58,
139,201,169,235,212,158,249,180,106,93,204,178,22,48,96,93,231,105,201,157,100,224,42,8,
136,111,200,23,68,255,117,235,53,232,133,91,197,83,127,176,92,245,189,228,191,106,152,107,
241,4,83,122,202,74,15,252,2,136,123,72,235,95,226,181,72,139,210,76,170,131,38,148,
41,42,186,240,219,232,4,115,21,156,194,184,117,53,241,141,209,126,37,236,167,63,42,126,
234,206,69,43,65,174,72,131,9,225,199,196,159,240,173,93,6,244,181,157,6,2,218,137,
75,56,95,52,156,175,115,56,159,145,212,240,150,5,113,64,219,204,53,13,228,20,239,199,
109,123,182,240,168,144,253,191,127,124,115,235,236,205,215,250,112,57,94,61,189,185,90,46,
239,45,31,248,76,117,124,107,199,25,156,45,131,205,211,137,25,115,198,204,43,81,173,177,
44,120,39,77,19,196,70,92,223,49,89,193,98,33,111,211,233,132,70,203,176,210,44,187,
155,173,22,84,35,173,238,137,23,48,195,33,133,225,115,171,125,254,234,207,25,190,152,51,
124,49,99,248,24,217,101,231,49,190,39,246,81,199,47,208,224,202,239,225,89,160,39,185,
56,192,80,8,246,158,212,235,95,122,121,98,22,226,63,31,173,142,191,120,192,139,85,131,
108,212,161,176,232,81,58,210,216,184,203,42,167,206,34,45,112,51,80,169,147,252,21,81,
144,236,204,138,44,110,108,29,244,231,232,187,4,157,101,161,199,14,60,155,105,232,177,211,
147,135,130,132,40,125,74,193,243,18,57,100,20,50,78,98,3,19,104,95,40,119,100,29,
226,26,19,136,108,21,76,208,7,99,2,157,42,93,179,173,91,79,165,19,15,56,38,78,
207,248,63,2,3,241,255,211,14,254,103,20,54,144,230,230,78,95,189,126,252,217,241,119,
181,243,63,158,254,242,236,151,75,252,124,254,121,145,141,160,190,54,118,181,229,190,54,191,
44,239,237,73,85,85,42,242,248,119,93,38,164,50,103,85,250,75,41,94,178,90,119,200,
75,180,172,8,239,66,90,16,197,110,185,234,201,112,135,99,219,154,60,16,238,252,162,221,
14,230,78,48,163,129,1,65,189,87,241,74,194,243,239,218,178,101,3,122,159,189,83,48,
119,37,252,170,140,97,149,189,218,53,246,234,236,205,249,201,25,148,10,202,179,244,254,234,
211,111,190,225,10,115,74,122,167,58,58,87,87,219,38,240,74,221,19,185,241,50,114,109,
161,107,141,44,156,55,225,130,179,141,149,34,193,194,104,99,154,166,112,167,171,74,118,188,
74,52,133,49,248,63,25,75,224,162,10,165,231,176,42,79,191,219,205,244,243,60,134,85,
208,194,176,137,134,237,187,117,111,225,76,16,79,196,13,71,116,19,98,65,147,197,162,182,
28,26,28,216,93,8,120,108,143,67,151,189,86,236,121,123,112,138,120,187,72,114,55,17,
70,95,127,245,215,221,19,93,24,255,253,151,203,163,127,30,255,106,117,143,103,179,49,46,
24,45,122,173,130,104,182,242,108,226,42,205,215,118,226,47,139,90,206,94,75,170,82,71,
88,34,133,185,245,177,42,112,150,34,207,119,77,14,153,25,33,117,172,74,152,49,223,46,
193,0,238,44,57,77,135,67,216,160,188,49,65,12,218,182,217,206,212,206,160,75,111,161,
63,159,188,189,117,108,105,74,163,17,222,147,27,191,167,216,15,140,71,109,113,26,22,68,
86,59,168,236,108,209,164,7,183,5,141,131,94,188,58,57,253,236,236,201,219,151,252,93,
143,31,63,88,173,62,89,222,243,203,143,56,252,7,162,51,162,77,15,155,125,18,31,79,
246,174,178,158,217,152,69,44,38,39,94,112,228,53,62,157,167,9,154,162,69,159,10,246,
123,83,96,23,157,53,179,93,185,201,17,149,187,245,120,86,104,157,167,93,199,16,21,61,
138,235,15,231,44,74,213,173,10,219,139,10,139,52,211,103,135,227,68,219,146,159,195,225,
228,212,84,41,166,86,182,118,7,219,157,255,2,110,143,121,182,175,61,56,127,251,35,229,
149,33,5,231,62,205,55,44,210,220,3,182,53,170,244,116,107,242,220,131,118,195,20,75,
227,10,29,90,117,43,33,146,138,96,94,100,1,186,81,121,216,167,192,147,41,138,99,110,
52,254,142,50,145,154,13,110,181,24,215,102,29,51,207,216,154,193,48,151,89,134,34,228,
32,247,37,198,12,229,43,2,62,54,32,111,116,227,8,31,197,231,81,170,73,148,123,131,
214,14,46,225,150,206,19,190,58,42,251,104,143,32,56,74,240,34,54,114,127,227,163,7,
218,108,76,54,62,84,220,105,202,233,157,215,237,163,11,79,110,233,116,244,207,239,253,248,
79,171,137,81,208,209,235,15,199,182,196,31,13,124,156,8,122,108,81,129,56,81,242,172,
246,30,120,206,240,207,104,121,114,36,37,98,227,180,168,78,127,152,183,125,166,235,52,16,
178,93,111,182,186,180,92,115,7,148,153,83,75,79,234,1,119,205,237,163,71,191,157,25,
28,119,163,54,17,9,227,231,89,173,59,186,253,38,239,53,156,70,3,12,161,67,16,170,
112,106,197,148,55,210,39,202,216,187,114,216,100,200,177,73,15,9,21,131,65,195,97,226,
70,93,102,44,209,57,143,188,116,86,34,253,226,122,152,31,24,38,121,35,67,36,29,35,
169,192,228,40,175,132,134,72,34,87,15,157,210,36,91,88,219,249,28,145,76,202,201,77,
60,167,127,69,150,23,227,222,144,72,30,70,94,164,212,98,219,20,92,184,122,251,170,33,
145,191,251,205,253,213,228,246,105,106,194,6,136,209,233,6,117,34,173,75,3,128,212,39,
82,141,128,42,254,126,122,245,228,212,92,60,171,227,239,243,215,71,220,8,152,92,183,77,
42,21,217,100,112,100,150,50,235,126,154,224,199,245,179,103,40,103,58,143,56,95,143,240,
227,229,34,241,246,103,179,59,95,218,110,62,253,240,225,165,50,112,53,75,252,77,183,137,
253,187,201,45,102,67,160,52,71,69,30,188,93,10,67,238,201,19,105,255,238,193,236,217,
85,33,137,230,179,191,35,47,69,222,195,86,8,197,209,75,21,99,70,30,102,229,16,106,
173,175,157,188,102,232,109,17,130,178,119,72,196,167,164,161,126,14,4,132,123,239,89,107,
50,177,195,195,237,44,224,180,115,242,65,57,28,21,10,226,19,100,108,162,111,154,156,68,
76,119,162,39,17,179,199,116,96,51,91,1,156,245,223,2,56,233,18,16,64,78,0,244,
17,137,152,98,98,223,61,253,195,244,55,37,15,15,31,60,188,220,124,112,171,201,64,194,
245,98,187,124,177,143,216,42,135,14,118,101,158,201,238,184,159,107,0,149,120,153,239,158,
26,245,178,250,199,13,4,7,129,216,139,72,19,90,68,173,43,244,206,41,64,154,250,204,
8,69,93,102,110,175,157,219,114,198,47,246,172,81,228,204,236,35,163,184,143,106,65,6,
3,253,125,212,54,69,93,64,49,177,231,152,226,84,173,234,135,82,242,174,230,2,190,215,
0,198,34,0,87,233,153,211,246,109,42,230,194,49,141,180,25,161,128,86,156,64,215,79,
62,217,53,171,120,126,160,56,71,238,0,54,68,147,173,141,10,162,71,252,106,51,252,97,
11,143,14,225,187,110,121,224,51,56,65,243,93,208,41,0,191,55,7,131,222,92,237,39,
51,9,196,210,119,79,93,84,18,128,175,242,0,31,14,167,122,56,17,192,240,237,235,30,
66,231,15,90,61,186,141,83,92,21,29,113,142,56,187,235,27,0,190,221,194,51,153,246,
249,196,41,255,132,140,35,42,142,160,53,228,246,208,71,136,49,147,195,92,181,83,46,146,
12,242,135,129,222,131,63,199,212,220,46,152,9,247,47,98,138,50,107,245,12,223,139,136,
239,181,14,223,219,165,157,193,25,60,111,227,147,249,122,51,253,149,14,202,228,41,76,107,
26,136,113,32,93,135,158,61,244,21,230,159,161,247,112,223,188,91,192,126,238,17,185,103,
52,35,44,121,237,213,252,61,131,209,125,251,244,103,58,71,247,157,223,77,104,222,17,75,
17,211,119,224,151,2,98,178,63,74,222,239,144,29,150,125,246,88,15,184,55,239,50,26,
112,0,254,175,174,113,235,229,217,251,95,29,129,11,231,8,188,224,105,64,132,0,23,29,
109,239,12,122,159,159,23,212,28,35,233,101,73,92,154,189,218,236,20,60,112,251,210,83,
124,165,13,41,96,153,126,1,203,216,224,199,168,195,255,171,135,240,223,0,139,28,212,157,
207,139,28,199,21,199,167,155,169,110,211,77,35,186,119,70,242,200,107,140,3,2,177,87,
95,124,116,164,40,135,144,131,179,189,49,66,39,77,75,152,88,135,136,53,57,229,32,27,
5,12,14,36,132,192,46,222,133,128,32,202,162,157,252,1,185,228,24,66,8,57,230,150,
127,38,239,119,189,170,105,29,115,200,216,165,93,237,74,171,169,170,238,174,170,247,62,239,
251,253,159,189,62,141,209,24,8,167,69,28,48,206,242,36,240,32,101,76,201,30,22,196,
249,90,84,3,100,40,14,33,157,129,32,55,184,161,171,142,241,63,242,251,237,128,211,112,
46,119,94,6,240,197,49,27,229,54,60,219,21,25,232,96,40,136,205,105,26,84,136,41,
196,95,5,30,110,53,69,0,72,228,134,40,58,89,162,5,110,34,190,14,52,7,193,97,
248,224,128,15,141,171,141,183,135,2,168,110,237,152,179,34,246,152,81,63,81,45,168,69,
224,103,168,185,64,149,5,215,41,244,166,213,146,12,148,53,100,215,139,209,42,234,179,152,
203,214,141,177,135,180,25,235,177,129,150,94,167,109,88,137,142,223,102,205,216,31,139,31,
106,6,96,19,109,155,18,251,222,241,84,60,169,168,110,148,116,6,113,84,56,119,65,74,
49,241,161,74,251,133,21,14,28,0,155,101,15,191,64,222,64,104,43,144,145,132,168,57,
6,63,96,4,155,30,221,142,224,19,24,215,37,158,53,90,145,137,34,83,91,148,184,131,
134,246,182,75,180,232,69,189,62,240,222,69,159,94,68,130,209,23,217,227,112,14,133,139,
144,34,78,46,195,85,4,88,177,162,64,201,104,95,201,120,95,43,180,100,199,120,31,208,
135,160,119,8,173,71,213,62,224,16,91,136,143,13,250,48,66,146,14,128,68,180,75,198,
220,58,110,254,90,26,118,148,40,33,63,94,64,27,16,40,174,152,243,195,126,0,221,50,
192,10,6,215,7,16,138,201,11,201,62,6,18,105,74,86,107,223,9,99,97,143,49,235,
69,141,120,42,52,120,162,55,79,140,24,138,187,213,162,164,88,215,220,160,19,75,110,135,
168,76,68,235,18,110,19,58,213,68,68,56,17,155,22,45,135,138,93,128,120,35,82,104,
102,20,153,190,130,150,6,62,75,210,34,1,92,213,234,16,175,37,210,138,164,43,31,64,
114,20,177,228,180,16,252,85,37,198,90,176,125,133,236,84,244,213,220,253,254,11,253,252,
254,248,17,117,9,110,60,20,42,64,76,140,187,67,185,29,162,246,196,176,203,180,60,144,
187,20,68,145,178,23,196,195,67,172,78,210,32,172,99,23,10,73,33,81,65,8,210,137,
216,69,236,233,242,6,169,9,118,166,38,200,132,129,42,223,112,229,63,171,236,117,7,137,
58,215,238,222,117,97,111,251,222,1,29,225,209,133,156,240,52,140,80,144,35,22,201,64,
150,82,78,225,162,141,243,185,13,11,28,104,29,13,74,40,81,70,170,197,133,3,214,11,
68,220,16,29,234,132,0,18,181,183,62,42,137,241,55,88,28,112,61,243,182,139,75,189,
17,126,59,142,13,134,79,130,217,82,227,213,179,8,22,54,114,128,33,255,31,124,197,182,
84,134,212,132,240,6,146,196,104,36,91,137,58,129,32,37,90,150,58,170,108,207,156,96,
134,176,216,222,104,29,103,200,159,152,32,12,89,156,221,212,117,252,245,238,167,118,255,78,
227,56,110,39,66,238,28,118,87,235,121,44,75,166,232,9,30,211,83,42,244,84,36,139,
119,205,86,198,81,109,165,209,144,156,254,76,76,65,74,12,119,201,250,129,216,149,219,29,
16,118,29,246,137,251,53,227,180,152,64,91,13,247,10,214,30,132,182,116,173,127,122,121,
219,122,54,130,57,193,100,200,128,28,242,202,153,170,109,42,146,115,80,93,146,235,7,206,
184,198,6,225,77,136,232,243,166,211,129,53,202,13,90,45,76,180,109,228,175,129,111,106,
193,236,224,141,5,246,48,43,191,236,34,156,38,134,185,122,168,229,139,79,183,59,223,237,
110,155,16,34,204,88,175,162,61,189,226,160,168,208,27,91,132,179,184,249,77,86,153,212,
11,75,197,87,51,227,70,154,226,107,176,14,137,6,33,60,201,81,88,176,32,164,176,88,
214,17,52,66,210,144,248,172,133,116,151,26,108,212,58,190,54,135,62,58,25,38,248,164,
157,195,229,70,84,119,67,226,11,221,114,121,114,113,117,213,184,43,247,7,227,152,41,92,
113,154,140,25,59,190,80,96,77,128,100,113,129,162,38,200,152,45,133,148,99,58,112,233,
181,183,56,137,192,26,112,208,57,56,45,44,49,203,163,142,161,29,251,6,250,66,253,86,
176,57,87,77,216,59,36,50,202,249,192,78,235,236,210,32,186,227,63,223,124,194,166,159,
53,170,88,81,75,213,8,75,31,25,162,143,234,243,102,38,229,42,23,39,188,145,118,0,
83,141,164,63,104,242,143,234,117,12,189,70,153,231,5,44,58,37,27,111,35,35,136,64,
61,122,112,35,66,39,77,252,230,216,85,149,205,161,155,182,203,52,14,123,214,110,225,126,
246,132,57,188,235,88,7,211,218,219,93,71,21,185,49,117,243,60,40,196,163,155,108,222,
23,69,25,82,91,189,114,175,70,110,15,169,204,196,25,91,2,12,91,67,43,221,44,41,
102,164,94,24,180,2,23,162,199,168,66,133,69,36,230,40,31,35,231,204,72,97,130,244,
244,130,182,35,66,127,52,77,36,15,185,238,162,213,86,41,165,227,13,76,122,124,102,161,
254,19,55,145,66,179,246,78,36,234,34,18,253,175,113,37,212,183,226,135,222,16,21,105,
88,248,176,8,206,152,59,73,2,165,132,157,243,123,77,225,176,61,237,184,244,15,180,62,
31,237,84,24,163,137,110,229,36,203,44,78,201,191,176,177,165,74,183,192,181,138,203,111,
72,234,166,36,30,198,211,66,204,102,138,141,117,173,205,34,111,36,124,107,212,18,6,64,
68,221,254,76,127,188,252,126,196,169,249,254,92,233,83,83,24,235,200,215,213,5,41,202,
34,100,199,44,0,38,67,147,39,185,9,47,73,190,115,161,9,186,68,54,212,180,50,99,
50,202,155,41,234,127,209,112,46,34,38,13,173,248,168,73,166,22,158,181,227,193,90,166,
243,204,226,89,125,119,187,88,224,47,78,179,134,147,181,190,60,219,83,120,113,118,68,240,
33,142,242,176,118,201,164,222,202,96,6,86,196,58,146,51,203,180,139,38,189,207,199,49,
138,34,242,37,33,114,114,43,77,138,40,47,43,197,11,206,251,24,247,74,200,238,33,122,
163,8,127,29,124,230,192,88,61,23,49,118,137,17,114,155,204,166,70,173,59,13,49,168,
235,52,113,219,52,9,97,218,56,45,79,243,94,73,28,146,155,20,78,229,233,9,193,24,
74,178,158,70,21,123,158,62,79,246,17,116,38,106,47,102,88,235,242,221,209,246,164,74,
157,206,211,89,182,39,72,229,164,40,117,245,244,42,228,216,196,136,106,119,126,14,15,223,
70,69,227,143,71,32,152,237,6,224,118,80,107,161,4,191,152,186,40,185,4,68,18,169,
17,46,96,162,174,209,34,113,129,1,85,94,128,255,120,212,11,48,99,67,151,169,22,97,
89,158,157,34,199,203,130,64,131,172,53,230,36,44,231,60,143,228,57,22,178,111,64,12,
129,60,3,80,130,49,161,11,120,50,12,174,20,73,218,84,235,207,255,62,168,82,79,229,
196,151,91,38,247,247,180,252,184,116,96,232,51,9,185,155,30,254,187,105,82,151,23,215,
15,118,81,142,24,194,49,48,57,199,167,173,15,130,163,220,165,211,152,101,223,190,248,148,
30,246,84,189,4,74,117,195,197,251,90,99,180,108,223,167,34,173,185,133,82,147,140,117,
152,27,245,38,168,182,65,189,103,68,133,3,26,120,208,35,250,154,105,118,168,226,159,196,
229,225,11,100,184,86,87,25,26,200,169,85,76,160,192,191,213,210,71,239,7,41,154,229,
141,162,129,65,229,253,250,40,239,215,161,196,53,161,129,70,51,100,50,164,28,171,186,188,
108,174,97,50,100,135,242,213,118,186,255,144,31,71,44,94,25,107,67,27,199,86,187,45,
7,70,200,249,27,94,221,79,7,138,131,226,117,112,218,127,166,213,229,88,191,212,16,151,
73,216,72,170,213,94,159,35,152,234,65,34,69,18,249,147,50,68,57,146,125,9,32,142,
172,114,123,139,37,158,37,223,196,100,151,98,78,137,216,10,77,8,157,251,233,236,31,31,
175,9,176,223,197,250,43,86,7,28,26,95,6,227,64,54,167,12,72,109,141,242,87,68,
7,146,44,155,84,239,126,243,201,155,159,93,107,104,113,154,94,76,199,206,45,130,44,162,
247,169,144,120,158,177,247,133,87,139,237,143,10,207,208,36,112,160,175,8,140,136,96,230,
197,154,131,102,33,51,101,12,51,86,177,209,170,190,240,88,144,178,58,165,165,165,92,42,
202,68,95,17,191,132,168,23,236,226,59,34,10,49,144,19,53,23,36,119,73,37,153,88,
247,167,183,51,222,245,11,178,113,141,23,50,71,64,141,208,212,121,184,133,238,153,164,135,
167,1,221,175,119,15,191,123,118,182,251,145,172,247,31,254,99,154,238,221,123,188,37,48,
25,65,66,252,137,101,25,156,234,40,61,228,13,34,76,157,155,75,103,124,23,161,194,132,
35,227,230,228,45,205,196,96,214,113,183,224,61,64,102,3,153,18,81,222,130,55,135,4,
19,8,144,249,52,42,75,77,173,254,188,43,152,108,84,245,168,213,64,197,241,176,246,177,
246,129,162,59,13,154,22,171,22,97,161,123,14,2,3,203,154,56,64,224,2,169,181,168,
64,3,43,197,225,187,12,6,162,235,43,173,225,175,158,125,120,61,61,186,60,122,99,43,
5,190,146,44,101,75,118,60,13,41,233,193,22,22,113,181,4,248,173,83,95,221,154,77,
175,75,143,12,122,191,68,121,246,224,136,16,14,88,150,115,151,125,46,159,89,90,229,105,
33,76,129,15,177,20,169,97,116,153,243,133,254,135,149,190,188,197,192,57,189,45,184,160,
123,207,203,14,134,31,150,228,53,210,130,216,4,25,44,16,25,52,21,66,169,145,91,55,
20,187,82,227,93,54,67,128,31,65,198,187,21,25,239,214,234,106,140,184,32,54,42,108,
124,252,187,163,215,95,92,157,79,175,149,216,159,78,95,78,211,151,211,167,167,184,135,226,
114,210,25,243,193,186,114,39,123,186,81,4,224,100,30,13,121,26,124,178,212,66,209,149,
84,175,155,90,24,191,5,160,41,189,163,177,83,195,19,147,239,194,158,45,197,30,9,155,
220,123,149,228,109,149,181,8,93,94,44,7,32,36,110,50,165,1,5,56,20,183,162,57,
238,45,47,170,138,215,10,13,155,163,254,196,30,253,232,226,250,236,242,165,174,179,211,95,
159,76,63,254,131,80,97,7,210,214,174,142,193,61,180,107,231,252,147,236,211,27,175,195,
45,197,38,18,195,59,32,40,45,72,166,71,241,51,236,60,65,74,3,127,77,7,186,38,
32,176,46,22,115,7,189,183,207,64,153,193,52,154,207,143,153,253,144,58,207,250,243,98,
48,65,165,76,225,56,36,128,102,235,106,133,90,134,144,58,120,72,119,116,78,187,117,235,
32,120,208,143,161,88,20,13,92,15,137,209,49,68,162,241,107,6,250,225,245,7,32,23,
31,231,126,221,124,182,187,122,84,74,116,24,121,251,237,244,79,157,2,29,58,213,128,116,
168,95,166,111,56,144,148,7,34,126,136,141,225,92,224,237,133,215,35,130,99,101,81,24,
100,79,196,225,222,200,250,197,211,104,154,140,172,172,231,54,42,2,66,199,113,110,234,125,
4,115,31,5,84,2,36,84,94,89,80,39,160,229,97,214,54,48,9,25,95,18,73,127,
116,254,205,245,83,141,62,255,103,59,126,62,77,191,252,236,148,152,71,1,232,208,185,88,
156,143,113,108,104,59,73,0,221,192,130,153,4,209,53,156,215,160,193,49,8,222,219,62,
167,185,141,144,219,152,122,241,61,199,77,189,69,40,177,154,129,2,19,35,81,137,1,104,
85,205,160,217,142,243,226,40,10,41,254,102,178,75,111,77,20,35,119,146,133,20,7,237,
175,105,69,138,140,98,233,92,111,138,204,165,88,149,33,51,160,185,40,83,69,86,39,249,
150,244,172,170,226,167,249,32,104,111,141,39,148,68,234,16,131,209,244,158,223,219,159,227,
197,221,169,191,243,137,206,241,116,231,206,118,59,53,185,127,79,169,139,224,190,218,125,102,
41,47,206,152,85,130,247,41,93,200,205,48,186,119,30,62,187,250,137,253,203,127,135,229,
230,228,47,72,136,226,34,175,31,253,54,42,174,235,193,115,125,81,67,215,9,47,218,161,
34,53,191,41,221,219,74,180,107,149,215,236,72,138,144,41,67,36,255,180,70,252,124,123,
70,214,193,248,24,89,78,167,207,159,223,127,242,209,244,55,212,141,28,132,137,220,12,33,
204,12,203,156,35,116,42,132,230,248,196,76,106,95,119,201,42,59,216,89,38,79,69,21,
54,81,53,19,192,195,247,212,95,87,220,108,186,40,166,8,86,70,2,187,192,3,240,223,
19,131,110,77,16,217,188,58,186,26,68,181,224,249,167,203,190,223,109,240,190,173,137,32,
116,84,184,212,55,47,82,61,32,244,152,64,71,123,218,98,58,236,171,87,55,47,12,115,
56,253,197,184,65,216,114,93,123,41,72,85,82,202,205,154,147,183,89,122,253,227,104,216,
140,191,36,254,49,244,38,55,100,132,154,73,228,173,158,94,156,125,110,98,75,80,206,56,
141,47,55,211,244,192,28,34,234,92,51,211,44,221,18,5,216,202,87,133,236,9,11,182,
206,178,141,48,45,37,114,239,62,125,244,173,42,53,44,30,108,225,148,242,241,6,7,81,
94,248,137,93,136,13,210,97,249,122,82,135,84,26,211,179,149,246,187,68,137,52,147,60,
36,61,198,25,57,198,199,47,159,125,107,103,180,143,191,28,167,31,2,218,24,64,101,142,
8,74,228,28,227,13,152,75,89,207,104,164,134,25,83,232,172,200,199,187,36,8,195,59,
199,51,190,186,188,60,50,74,106,59,34,209,231,175,53,60,172,200,59,164,119,89,70,247,
102,241,140,144,219,64,130,121,177,114,211,185,146,239,11,190,186,194,198,210,151,62,148,226,
103,108,14,205,238,81,45,148,166,249,251,104,30,96,163,2,134,56,236,165,169,143,157,216,
78,238,120,154,78,78,58,113,205,234,201,244,161,235,4,154,27,196,39,119,133,17,100,204,
4,246,144,8,235,91,75,77,155,206,198,158,174,33,155,254,213,139,22,176,72,224,34,107,
9,124,226,218,71,144,171,99,56,65,235,176,244,123,17,255,179,174,254,20,65,169,95,61,
217,190,64,66,147,132,11,1,117,124,127,213,181,14,205,52,161,66,118,56,230,23,34,18,
96,112,28,222,7,92,102,131,210,230,33,14,96,81,53,206,221,88,72,71,120,193,93,96,
88,160,106,1,111,196,224,88,255,189,115,71,54,62,249,57,168,63,46,217,43,250,144,44,
134,189,189,113,143,238,155,153,221,48,156,126,11,220,49,116,11,226,54,193,84,19,84,10,
7,86,41,236,189,106,227,211,248,175,156,140,95,33,64,211,145,248,33,64,143,135,221,10,
6,163,69,224,69,127,242,42,115,52,246,110,198,248,215,12,68,188,27,197,38,84,247,208,
169,40,154,150,97,71,29,89,125,176,188,113,248,1,146,140,216,64,236,178,133,193,111,197,
103,76,73,130,213,226,40,190,213,231,207,25,78,93,45,25,84,109,153,200,0,252,66,121,
71,192,94,230,212,16,223,124,47,225,31,67,198,63,102,21,186,56,149,142,127,228,232,105,
101,223,167,76,166,123,0,152,37,244,215,94,126,51,148,190,82,158,202,198,36,220,154,11,
208,210,41,27,134,3,164,213,58,165,163,255,31,49,199,255,2,
};

/* ---- Your widgets ---- */
#if __has_include("src/ui/ui.h")
#include "src/ui/ui.h"
#else
#include "ui/ui.h"
#endif

static lv_lva_slot_t lva_slots[19];

/* Adds each animation when its screen is built, and again if the screen is rebuilt. */
void lva_animations(void)
{
    lv_lva_attach(&lva_slots[0], ui_HomeIcons, lva_bee50, sizeof(lva_bee50));
    lv_lva_attach(&lva_slots[1], ui_HomeFilm, lva_clapper40, sizeof(lva_clapper40));
    lv_lva_attach(&lva_slots[2], ui_HomeStream, lva_dish40, sizeof(lva_dish40));
    lv_lva_attach(&lva_slots[3], ui_HomeSound, lva_speaker40, sizeof(lva_speaker40));
    lv_lva_attach(&lva_slots[4], ui_HomeResults, lva_tube40, sizeof(lva_tube40));
    lv_lva_attach(&lva_slots[5], ui_Fish10, lva_fish10, sizeof(lva_fish10));
    lv_lva_attach(&lva_slots[6], ui_Fish16, lva_fish16, sizeof(lva_fish16));
    lv_lva_attach(&lva_slots[7], ui_Fish24, lva_fish24, sizeof(lva_fish24));
    lv_lva_attach(&lva_slots[8], ui_Fish32, lva_fish32, sizeof(lva_fish32));
    lv_lva_attach(&lva_slots[9], ui_Fish50, lva_fish50, sizeof(lva_fish50));
    lv_lva_attach(&lva_slots[10], ui_HomeBig, lva_fish50, sizeof(lva_fish50));
    lv_lva_attach(&lva_slots[11], ui_Rocket, lva_rocket50, sizeof(lva_rocket50));
    lv_lva_attach(&lva_slots[12], ui_Robot, lva_robot50, sizeof(lva_robot50));
    lv_lva_attach(&lva_slots[13], ui_Party, lva_party50, sizeof(lva_party50));
    lv_lva_attach(&lva_slots[14], ui_Whale, lva_whale50, sizeof(lva_whale50));
    lv_lva_attach(&lva_slots[15], ui_Bell, lva_bell50, sizeof(lva_bell50));
    lv_lva_attach(&lva_slots[16], ui_Plant, lva_plant50, sizeof(lva_plant50));
    lv_lva_attach(&lva_slots[17], ui_BigFish, lva_fish200, sizeof(lva_fish200));
    lv_lva_attach(&lva_slots[18], ui_FullScreen, lva_full, sizeof(lva_full));
    static const lvv_player_setup_t film = { LIBRARY_CODE, "", 8566, 4, 5, 8 };
    lvv_player_run(ui_FilmPanel, &film);
}

void user_loop(void)
{
    lva_animations();
}

/* ==== Added for VideoTestUI. Everything above is exactly what ESP32_Media_Encoder exports, apart from LIBRARY_CODE. ==== */
#include "test_numbers.h"
#include <esp_timer.h>

int test_animations(int *failed)
{
    int shown = 0;
    *failed = 0;
    for (size_t i = 0; i < sizeof(lva_slots) / sizeof(lva_slots[0]); i++) {
        shown += lva_slots[i].anim != NULL;
        *failed += lva_slots[i].failed;
    }
    return shown;
}

/* Unpacks one animation from start to end, flat out. */
bool test_unpack(bool full, uint32_t *average_us, uint32_t *worst_us)
{
    const uint8_t *data = full ? lva_full : lva_fish200;
    lva_t a;
    if (!lva_open(&a, data, full ? sizeof(lva_full) : sizeof(lva_fish200))) return false;
    uint8_t *pixels = lv_lva_memory((size_t)a.stride * a.rows, true), *work = lv_lva_memory(lva_work_size(&a), false);
    bool ok = pixels && work;
    if (ok) lva_start(&a, pixels, work);
    int64_t all = 0, worst = 0;
    int n = a.frames;
    for (int i = 0; ok && i < n; i++) {
        int64_t t = esp_timer_get_time();
        ok = lva_next(&a, NULL, NULL);
        t = esp_timer_get_time() - t;
        all += t;
        if (t > worst) worst = t;
        vTaskDelay(1);
    }
    free(pixels);
    free(work);
    *average_us = n ? (uint32_t)(all / n) : 0;
    *worst_us = (uint32_t)worst;
    return ok;
}

void test_film(test_film_t *f)
{
    memcpy(f->id, lvv_p.film, sizeof(f->id));
    f->active = lvv_p.active;
    f->loading = lvv_p.active && (lvv_p.waiting || !lvv_p.playing);
    f->paused = lvv_p.paused;
    f->sound = lvv_p.sound_open;
    f->now_ms = lvv_p.now_ms;
    f->length_ms = lvv_p.length_ms;
    f->ahead_ms = lvv_p.active && lvv_p.received_ms > lvv_p.now_ms ? lvv_p.received_ms - lvv_p.now_ms : 0;
    f->late = lvv_p.late;
    f->unpack_us = lvv_p.unpack_us;
    f->copy_us = lvv_p.copy_us;
    f->computer = lvv_p.found && lvv_p.status == LVV_READY;
    f->bad_code = lvv_p.status == LVV_BAD_CODE;
}

bool test_find_film(bool on_card, char id[16], char name[64])
{
    bool got = false;
    if (!lvv_p.lock) return false;
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    for (uint32_t i = 0; i < lvv_p.film_count && !got; i++) {
        const lvv_film_t *f = &lvv_p.films[i];
        if ((strncmp(f->id, "sd", 2) == 0) != on_card || (on_card && !strstr(f->name, TEST_FILM))) continue;
        memcpy(id, f->id, 16);
        memcpy(name, f->name, 64);
        got = true;
    }
    xSemaphoreGive(lvv_p.lock);
    return got;
}

void test_look_at_card(void) { lvv_p.card_seen = 0xffffffffu; }
