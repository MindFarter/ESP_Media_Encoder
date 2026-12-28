// The film player's own buttons, as my_animations.cpp has them.
#pragma once
#include <stdint.h>

#ifndef LIBRARY_CODE
#error "Choose the PlatformIO engine in Vundu_Lab. This project is not set up for the Arduino IDE."
#endif

void user_loop(void);
extern "C" {
void lvv_player_play(const char *id, uint32_t ms);
void lvv_player_pause(bool pause);
void lvv_player_skip(int seconds);
void lvv_player_stop(void);
}
