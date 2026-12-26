// Runs the exported my_animations.cpp in real LVGL, with a pretend screen, and checks every pixel.
#include "project/src/ui/ui.h"
#include "../../player/lva.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

extern "C" { lv_obj_t *ui_Worker, *ui_Bell, *ui_Panel; }
void user_loop(void);

static const int W = 240, H = 320;
static uint16_t screen_px[W * H];
static uint32_t now;
static long sent;
static bool pressed;
static int clicks;

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = lv_area_get_width(a);
    for (int y = a->y1; y <= a->y2; y++, px += w * 2) memcpy(screen_px + y * W + a->x1, px, w * 2);
    sent += w * lv_area_get_height(a);
    lv_display_flush_ready(d);
}
static void loop(int ms) { for (; ms > 0; ms -= 5) { now += 5; user_loop(); lv_timer_handler(); } }

static std::vector<uint8_t> load(const char *p)
{
    FILE *f = fopen(p, "rb");
    CHECK(f);
    std::vector<uint8_t> d(1 << 20);
    d.resize(fread(d.data(), 1, d.size(), f));
    fclose(f);
    return d;
}

/* Is the screen area at x, y showing exactly one of the animation's frames over this colour? */
static int frame_shown(const std::vector<uint8_t> &file, int x0, int y0, lv_color_t back)
{
    lva_t a;
    CHECK(lva_open(&a, file.data(), file.size()));
    std::vector<uint8_t> px(a.stride * a.rows), work(lva_work_size(&a)), pal(1024);
    lva_palette(&a, pal.data());
    lva_start(&a, px.data(), work.data());
    for (int f = 0; f < a.frames; f++) {
        CHECK(lva_next(&a, NULL, NULL));
        bool same = true;
        for (int y = 0; same && y < a.h; y++)
            for (int x = 0; same && x < a.w; x++) {
                const uint8_t *c = &pal[px[y * a.stride + x] * 4];
                uint16_t s = screen_px[(y0 + y) * W + x0 + x];
                auto near = [&](int want, int bk, int got, int step) { return abs((want * c[3] + bk * (255 - c[3])) / 255 - got) <= step * 2; };
                same = near(c[2], back.red, (s >> 11) << 3, 8) && near(c[1], back.green, (s >> 5 & 63) << 2, 4) && near(c[0], back.blue, (s & 31) << 3, 8);
            }
        if (same) return f;
    }
    return -1;
}

static lv_obj_t *second;
static void build_second()
{
    second = lv_obj_create(NULL);
    ui_Panel = lv_obj_create(second);
    lv_obj_remove_style_all(ui_Panel);
    lv_obj_set_size(ui_Panel, W, H);
}

int main(int, char **argv)
{
    auto worker = load(argv[1]), bell = load(argv[2]), scene = load(argv[3]);
    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return now; });
    lv_display_t *d = lv_display_create(W, H);
    static uint8_t buf[W * 40 * 2];
    lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, [](lv_indev_t *, lv_indev_data_t *t) { t->point = {60, 60}; t->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED; });

    user_loop(); /* no widgets yet: must do nothing */

    lv_obj_t *first = lv_screen_active();
    lv_color_t blue = lv_color_make(0, 0, 248);
    ui_Worker = lv_button_create(first);
    lv_obj_remove_style_all(ui_Worker);
    lv_obj_set_style_bg_color(ui_Worker, blue, 0);
    lv_obj_set_style_bg_opa(ui_Worker, LV_OPA_COVER, 0);
    lv_obj_set_pos(ui_Worker, 20, 20);
    lv_obj_set_size(ui_Worker, 80, 80);
    lv_obj_add_event_cb(ui_Worker, [](lv_event_t *) { clicks++; }, LV_EVENT_CLICKED, NULL);

    /* The icon plays on the button, see-through, one right frame after another. */
    int seen = 0, last = -1;
    for (int i = 0; i < 60; i++) {
        loop(85);
        int f = frame_shown(worker, 35, 35, blue);
        CHECK(f >= 0);
        seen += f != last;
        last = f;
    }
    CHECK(seen > 10); /* some animations hold each drawing for several frames */
    CHECK(lv_obj_get_child_count(ui_Worker) == 1);

    /* The button still works through it. */
    pressed = true; loop(100); pressed = false; loop(100);
    CHECK(clicks == 1);

    /* Only the changed parts are sent to the screen. */
    sent = 0; loop(2000);
    printf("50x50 icon: %ld pixels sent per frame, whole icon is 2500\n", sent / 24);
    CHECK(sent / 24 < 2500);

    /* A screen that is built later, played, thrown away, and built again. */
    lv_mem_monitor_t before, after;
    lv_mem_monitor(&before);
    for (int round = 0; round < 3; round++) {
        build_second();
        lv_screen_load(second);
        loop(500);
        CHECK(frame_shown(scene, 0, 0, lv_color_white()) >= 0);
        sent = 0; loop(2000);
        if (!round) printf("240x320 scene: %ld pixels sent per frame, whole screen is %d\n", sent / 30, W * H);
        lv_screen_load(first);
        sent = 0;
        loop(200);
        lv_obj_delete(second);
        if (round & 1) ui_Panel = NULL; /* the player must cope whether or not the name is cleared */
        loop(200);
        CHECK(frame_shown(worker, 35, 35, blue) >= 0);
    }
    lv_mem_monitor(&after);
    CHECK(after.free_size + 512 > before.free_size);

    /* Hidden animations rest. */
    lv_obj_add_flag(ui_Worker, LV_OBJ_FLAG_HIDDEN);
    loop(100); sent = 0; loop(1000);
    CHECK(sent == 0);
    (void)bell;
    lv_deinit();
    printf("LVGL %d.%d.%d: all good\n", lv_version_major(), lv_version_minor(), lv_version_patch());
}
