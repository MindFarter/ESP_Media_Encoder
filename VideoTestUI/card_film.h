// Puts the test film on the SD card, in /films, so there is something to play. It never touches your other files.
#pragma once
#include <stdint.h>

enum { FILM_NO_CARD, FILM_COPYING, FILM_ON_CARD, FILM_FAILED };

void card_film_poll(bool may_copy);
void card_film_let_go(void); // the card is being taken out
int card_film_state(void);
int card_film_percent(void);
bool card_film_older(void);                 // the new test film would not go on, so the one already there is used
uint32_t card_film_write_speed(void);      // KB a second, 0 if it was already there
uint32_t card_film_read_speed(bool *same); // reads a piece back, checks it, KB a second. Takes about a second
