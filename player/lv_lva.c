#include "lv_lva.h"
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
