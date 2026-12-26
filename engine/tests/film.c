/* Plays an .lvv file with the board's decoder, writing every picture to argv[2].
 * Then plays damaged copies; the memory checker stops it if any read or write strays. */
#include "../../player/lvv.h"
#include <stdio.h>
#include <stdlib.h>

static uint16_t *screen;
static const lvv_t *playing;
static void changed(void *user, int row, int x1, int x2)
{
    (void)user;
    if (row < 0 || row * 16 >= playing->h || x1 < 0 || x2 >= playing->w || x1 > x2) abort();
    for (int y = row * 16; y < row * 16 + 16; y++) memcpy(screen + y * playing->w + x1, playing->pixels + y * playing->w + x1, (size_t)(x2 - x1 + 1) * 2);
}

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int play(const uint8_t *d, size_t n, FILE *out)
{
    static lvv_t f;
    size_t head = n >= 8 ? lvv_head_size(d) : 0, at = head;
    if (!head || head > n || !lvv_open(&f, d, head)) return 1;
    f.pixels = calloc((size_t)f.w * f.h, 2);
    f.before = malloc((size_t)f.w * (LVV_BLOCK + LVV_REACH) * 2);
    screen = calloc((size_t)f.w * f.h, 2);
    playing = &f;
    int bad = 0;
    while (at + 8 <= n && d[at] != LVV_END) {
        size_t size = u32(d + at) >> 8;
        if (size > n - at - 8) { bad = 1; break; }
        /* Its own copy, so reading one byte too many is caught. */
        uint8_t *r = malloc(size ? size : 1);
        memcpy(r, d + at + 8, size);
        if (d[at] == LVV_SOUND) {
            int16_t pcm[2048];
            lvv_sound(r, size, pcm, 1024, 256);
        } else {
            if (!lvv_picture(&f, r, size, d[at] == LVV_FULL, changed, NULL)) bad = 1;
            if (out) fwrite(screen, 2, (size_t)f.w * f.h, out);
        }
        free(r);
        at += 8 + size;
    }
    free(f.pixels);
    free(f.before);
    free(screen);
    return bad;
}

int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    size_t n = (size_t)ftell(f);
    rewind(f);
    uint8_t *d = malloc(n);
    if (argc < 3 || fread(d, 1, n, f) != n) return 2;
    fclose(f);
    FILE *out = fopen(argv[2], "wb");
    if (play(d, n, out)) return 3;
    fclose(out);
    size_t head = lvv_head_size(d), rounds = argc > 3 ? (size_t)atoi(argv[3]) : 0;
    srand(1);
    for (size_t i = 0; i < rounds; i++) {
        uint8_t *bad = malloc(n);
        memcpy(bad, d, n);
        for (int k = rand() % 20 + 1; k--;) bad[(i % 4 ? head : 0) + (size_t)rand() % (i % 4 ? n - head : head)] = (uint8_t)rand();
        if (i % 4 == 0) { /* get past the header's own check */
            uint32_t c = 0xffffffffu;
            for (size_t b = 0; b < head; b++) {
                c ^= b >= 36 && b < 40 ? 0 : bad[b];
                for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
            }
            for (int k = 0; k < 4; k++) bad[36 + k] = (uint8_t)(~c >> k * 8);
        }
        play(bad, n, NULL);
        free(bad);
    }
    free(d);
    return 0;
}
