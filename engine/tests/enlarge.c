/* Enlarging a picture to fit the panel: any part drawn alone gives the same as drawing it all, and nothing outside is touched. */
#include "lvv.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    static const int sizes[][4] = { { 240, 128, 320, 240 }, { 320, 176, 320, 240 }, { 320, 240, 320, 240 }, { 240, 320, 240, 320 }, { 240, 128, 240, 320 },
                                    { 16, 16, 320, 240 }, { 160, 240, 320, 240 }, { 208, 240, 320, 240 }, { 320, 176, 319, 177 }, { 240, 144, 480, 320 } };
    for (int k = 0; k < 20; k++) {
        const int *z = sizes[k / 2];
        int w = z[0], h = z[1], full = k & 1;
        lvv_fit_t f = lvv_fit(w, h, z[2], z[3], full);
        assert(f.w <= z[2] && f.h <= z[3]);
        if (full) assert(f.w >= z[2] - 1 && f.h >= z[3] - 1); /* no margins */
        size_t from = (size_t)w * h, to = (size_t)f.w * f.h;
        uint16_t *a = malloc(from * 2), *b = malloc(to * 2), *c = malloc(to * 2);
        uint32_t *room = malloc((size_t)f.w * 8);
        assert(a && b && c && room);
        for (size_t i = 0; i < from; i++) a[i] = (uint16_t)rand();
        int all[4] = { 0, 0, w, h };
        lvv_enlarge(a, w, h, b, &f, all, room);
        for (int t = 0; t < 200; t++) {
            int x = rand() % (w / 16) * 16, y = rand() % (h / 16) * 16, part[4] = { x, y, x + 16, y + 16 }, again[4] = { 0, 0, w, h };
            for (int i = 0; i < 256; i++) a[(y + i / 16) * w + x + i % 16] = (uint16_t)rand();
            lvv_enlarge(a, w, h, b, &f, part, room);
            lvv_enlarge(a, w, h, c, &f, again, room);
            assert(memcmp(b, c, to * 2) == 0);
        }
        for (size_t i = 0; i < from; i++) a[i] = 0xb5d7; /* one plain colour stays exactly that colour */
        int plain[4] = { 0, 0, w, h };
        lvv_enlarge(a, w, h, b, &f, plain, room);
        for (size_t i = 0; i < to; i++) assert(b[i] == 0xb5d7);
        free(a), free(b), free(c), free(room);
    }
    puts("ok");
    return 0;
}
