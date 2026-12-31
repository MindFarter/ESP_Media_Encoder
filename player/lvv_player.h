/* Plays films from the ESP32_Media_Encoder Library on an ESP32 with PSRAM, over Wi-Fi. LVGL 9. */
#ifndef LVV_PLAYER_H
#define LVV_PLAYER_H

#include "lvv.h"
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
