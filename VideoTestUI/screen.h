// The panel and LVGL's display, set up the way LCD Wizard sets up this board.
#pragma once
#include <stdint.h>

bool screen_begin(void);
void screen_speed(uint8_t mhz);
void screen_shake(void); // sends a whole screen of busy, near-black dots: the hardest thing the card has to sit through
void screen_again(void); // draws everything afresh

typedef struct {
    uint32_t pictures; // times the screen was redrawn
    uint32_t pixels;   // how many pixels were sent
    uint32_t sent_us;  // and how long that took
} screen_count_t;
extern screen_count_t screen_count;
