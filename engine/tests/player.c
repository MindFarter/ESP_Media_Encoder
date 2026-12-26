/* Decodes argv[1] twice with the board's player and writes the frames to argv[2].
 * Then feeds it thousands of damaged copies; the memory checker stops it if any read or write strays. */
#include "../../player/lva.h"
#include <stdio.h>
#include <stdlib.h>

static uint32_t crc(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        if (i >= 28 && i < 32) continue;
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
    }
    return ~c;
}

static uint8_t *shown;
static const lva_t *playing;
static void changed(void *user, int x1, int y1, int x2, int y2)
{
    (void)user;
    if (x1 < 0 || y1 < 0 || x2 >= playing->w || y2 >= playing->h || x1 > x2 || y1 > y2) abort();
    for (int y = y1; y <= y2; y++) memcpy(shown + y * playing->w + x1, playing->pixels + y * playing->stride + x1, (size_t)(x2 - x1 + 1));
}

static int play(const uint8_t *data, size_t size, FILE *out)
{
    lva_t a;
    if (!lva_open(&a, data, size)) return 1;
    uint8_t *px = malloc((size_t)a.stride * a.rows), *work = malloc(lva_work_size(&a));
    int bad = 0;
    lva_start(&a, px, work);
    playing = &a;
    shown = calloc(a.w, a.h);
    for (int i = 0; i < a.frames * 2 && !bad; i++) {
        bad = !lva_next(&a, changed, NULL);
        /* Write what a screen would show from the changed areas alone. */
        if (out && !bad) fwrite(shown, 1, (size_t)a.w * a.h, out);
    }
    free(shown);
    free(px);
    free(work);
    return bad;
}

int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END);
    size_t n = (size_t)ftell(f);
    rewind(f);
    uint8_t *data = malloc(n);
    if (argc < 3 || fread(data, 1, n, f) != n) return 2;
    fclose(f);
    FILE *out = fopen(argv[2], "wb");
    if (play(data, n, out)) return 3;
    fclose(out);
    lva_t size;
    lva_open(&size, data, n);
    printf("%zu\n", lva_work_size(&size) + (size_t)size.stride * size.rows);
    srand(1);
    for (int i = 0; i < 1500; i++) {
        uint8_t *bad = malloc(n);
        memcpy(bad, data, n);
        for (int k = rand() % 4 + 1; k--;) bad[rand() % 3 ? 32 + (size_t)rand() % (n - 32) : 6 + (size_t)rand() % 14] = (uint8_t)rand();
        uint32_t c = crc(bad, n); /* so the damage gets past the first check */
        for (int k = 0; k < 4; k++) bad[28 + k] = (uint8_t)(c >> k * 8);
        lva_t a;
        if (!lva_open(&a, bad, n) || (size_t)a.stride * a.rows * a.frames < 4000000) play(bad, n, NULL);
        free(bad);
    }
    free(data);
    return 0;
}
