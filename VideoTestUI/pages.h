// The screens.
#pragma once
#include <lvgl.h>

enum { PAGE_HOME, PAGE_ICONS, PAGE_BIG, PAGE_FULL, PAGE_FILM, PAGE_STREAM, PAGE_SOUND, PAGE_RESULTS, PAGE_WIFI, PAGE_CARD };

void pages_begin(void);
void pages_poll(void);
void page_open(int page);
int page_now(void);
void page_say(const char *text, uint32_t ms); // a short message at the bottom of any page. 0 ms: until the next one
