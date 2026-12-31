#include "lvv.h"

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
