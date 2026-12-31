// Lets the tests read what the players are doing. These are added at the end of my_animations.cpp.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TEST_FILM "Big Buck Bunny test"

typedef struct {
    char id[16]; // the film that is on
    bool active, loading, paused, sound, computer, bad_code;
    uint32_t now_ms, length_ms, ahead_ms, late, unpack_us, copy_us;
} test_film_t;

#ifdef __cplusplus
extern "C" {
#endif
int test_animations(int *failed);
bool test_unpack(bool full, uint32_t *average_us, uint32_t *worst_us);
void test_film(test_film_t *f);
bool test_find_film(bool on_card, char id[16], char name[64]);
void test_look_at_card(void);
#ifdef __cplusplus
}
#endif
