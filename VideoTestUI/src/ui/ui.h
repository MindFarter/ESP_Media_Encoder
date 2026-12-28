// The panels the animations and films go on. my_animations.cpp finds them here by name, as it does in an LCD Wizard export.
#pragma once
#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

// Home
extern lv_obj_t *ui_HomeIcons, *ui_HomeBig, *ui_HomeFilm, *ui_HomeStream, *ui_HomeSound, *ui_HomeResults;
// Icons, from 10 to 50 pixels
extern lv_obj_t *ui_Fish10, *ui_Fish16, *ui_Fish24, *ui_Fish32, *ui_Fish50;
extern lv_obj_t *ui_Rocket, *ui_Robot, *ui_Party, *ui_Whale, *ui_Bell, *ui_Plant;
// Large animations
extern lv_obj_t *ui_BigFish, *ui_FullScreen;
// Films
extern lv_obj_t *ui_FilmPanel;

#ifdef __cplusplus
}
#endif
