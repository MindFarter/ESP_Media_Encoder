#include <Arduino.h>
#include "card_film.h"
#include "hardware.h"
#include "test_numbers.h"

extern "C" const uint8_t media_film[], media_film_end[];
#define FINAL "/films/" TEST_FILM ".lvv"
#define PART  "/films/videotest.part"

static File file;
static uint32_t seen, at, speed, took;
static int state = FILM_NO_CARD;

static void fail(const char *why)
{
    if (file) file.close();
    state = FILM_FAILED;
    Serial.printf("card: the test film was not copied: %s\n", why);
}

static bool is_whole(const char *path, uint32_t size)
{
    if (!SD.exists(path)) return false;
    File f = SD.open(path, FILE_READ);
    bool ok = f && f.size() == size;
    if (f) f.close();
    return ok;
}

static void work(void)
{
    const uint32_t size = media_film_end - media_film;
    if (state != FILM_COPYING) { // a card that was not here before
        bool there = is_whole(FINAL, size);
        if (!there && is_whole("/films/bunny.lvv", size)) {
            SD.remove(FINAL);
            there = SD.rename("/films/bunny.lvv", FINAL);
        }
        if (there) { state = FILM_ON_CARD; test_look_at_card(); return; }
        if (!SD.exists("/films") && !SD.mkdir("/films")) return fail("no /films folder could be made");
        file = SD.open(PART, FILE_WRITE);
        if (!file) return fail("the card would not take a new file");
        at = took = speed = 0;
        state = FILM_COPYING;
        return;
    }
    uint32_t n = size - at < 8192 ? size - at : 8192, t = micros();
    if (file.write(media_film + at, n) != n) return fail("writing stopped. Is the card full?");
    took += micros() - t;
    at += n;
    if (at < size) return;
    file.close();
    SD.remove(FINAL);
    if (!SD.rename(PART, FINAL)) return fail("it could not be renamed");
    speed = (uint32_t)((uint64_t)size * 1000000 / 1024 / (took ? took : 1));
    state = FILM_ON_CARD;
    test_look_at_card();
}

void card_film_poll(bool may_copy)
{
    if (!card_present()) {
        if (!card_going()) state = FILM_NO_CARD;
        return;
    }
    if (seen != card_rev()) {
        seen = card_rev();
        state = FILM_NO_CARD;
    }
    if (!may_copy || state == FILM_ON_CARD || state == FILM_FAILED) return;
    panel_bus_take(); // the player may be looking at the card too
    work();
    panel_bus_give();
}

void card_film_let_go(void)
{
    if (file) file.close();
    state = FILM_NO_CARD;
}

int card_film_state(void) { return state; }
int card_film_percent(void) { return (int)((uint64_t)at * 100 / (media_film_end - media_film)); }
uint32_t card_film_write_speed(void) { return speed; }

uint32_t card_film_read_speed(bool *same)
{
    *same = false;
    if (state != FILM_ON_CARD) return 0;
    uint8_t *b = (uint8_t *)malloc(8192);
    if (!b) return 0;
    *same = true;
    uint32_t us = 0, done = 0;
    panel_bus_take();
    File f = SD.open(FINAL, FILE_READ);
    while (f && done < 1024 * 1024) {
        uint32_t t = micros();
        int n = f.read(b, 8192);
        us += micros() - t;
        if (n != 8192 || memcmp(b, media_film + done, 8192) != 0) { *same = false; break; }
        done += 8192;
    }
    if (f) f.close();
    panel_bus_give();
    free(b);
    if (!done) *same = false;
    return us ? (uint32_t)((uint64_t)done * 1000000 / 1024 / us) : 0;
}
