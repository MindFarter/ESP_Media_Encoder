#include "lva.h"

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
