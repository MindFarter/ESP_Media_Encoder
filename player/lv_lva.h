/* An LVGL 9 widget that plays an .lva animation. */
#ifndef LV_LVA_H
#define LV_LVA_H

#include "lva.h"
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
