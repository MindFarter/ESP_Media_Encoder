// "Test everything": one tap, then a list of what passed.
#pragma once
#include <stdint.h>

enum { RESULT_NONE, RESULT_PASS, RESULT_CHECK, RESULT_SKIP };
typedef struct {
    const char *name;
    int verdict;
    char text[260];
} result_t;

extern result_t results[];
extern const int result_count;

void tests_start(void);
void tests_stop(void);
bool tests_running(void);
void tests_print(void); // all the results, to the Monitor
void tests_poll(void);
void tests_loop_took(uint32_t busy_us); // from loop(), every time round
