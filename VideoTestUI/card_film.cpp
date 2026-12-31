#include <Arduino.h>
#include "card_film.h"
#include "hardware.h"
#include "test_numbers.h"

extern "C" const uint8_t media_film[], media_film_end[];
#define FINAL "/films/" TEST_FILM ".lvv"
#define PART  "/films/videotest.part"

static File file;
static uint32_t seen, at, speed, took, sum, again_at, best;
static int state = FILM_NO_CARD, tries;
static bool checking, older; // reading it back; and: the film on the card is not this one, but it will do

#define PIECE 8192u
#define TRIES 12

static bool is_whole(const char *path, uint32_t size)
{
    if (!SD.exists(path)) return false;
    File f = SD.open(path, FILE_READ);
    bool ok = f && f.size() == size;
    if (f) f.close();
    return ok;
}

// Writing can fail for a moment, above all while the Wi-Fi starts. So it is tried again, from the last good place.
static void stumble(const char *why)
{
    if (file) file.close();
    Serial.printf("card: %s at %lu KB (try %d of %d)\n", why, (unsigned long)(at / 1024), tries + 1, TRIES);
    if (++tries < TRIES) { again_at = millis() + 500 + tries * 250; return; }
    older = SD.exists(FINAL); // never touched until the new one is whole
    state = older ? FILM_ON_CARD : FILM_FAILED;
    Serial.println(older ? "card: the new test film would not go on. The older one on the card is used" : "card: the test film was not copied");
    if (older) test_look_at_card();
}

static bool open_part(void)
{
    if (file) return true;
    if (checking) file = SD.open(PART, FILE_READ);
    else if (at) {
        file = SD.open(PART, "r+");
        uint32_t have = file ? file.size() : 0;
        // The last piece may be half there, so that one is written again.
        at = (have < at ? have : at) / PIECE * PIECE;
        at -= at ? PIECE : 0;
    }
    if (!checking && !at) {
        if (file) file.close();
        file = SD.open(PART, FILE_WRITE);
    }
    return file && file.seek(at);
}

static void work(void)
{
    const uint32_t size = media_film_end - media_film;
    if (state != FILM_COPYING) { // a card that was not here before
        older = checking = false;
        at = took = sum = speed = best = 0;
        tries = 0;
        bool there = is_whole(FINAL, size);
        if (!there && is_whole("/films/bunny.lvv", size)) {
            SD.remove(FINAL);
            there = SD.rename("/films/bunny.lvv", FINAL);
        }
        if (there) { state = FILM_ON_CARD; test_look_at_card(); return; }
        state = FILM_COPYING;
        again_at = millis();
        return;
    }
    if ((int32_t)(millis() - again_at) < 0) return;
    if (!SD.exists("/films") && !SD.mkdir("/films")) return stumble("no /films folder could be made");
    if (!open_part()) return stumble("the test film could not be opened");
    uint32_t n = size - at < PIECE ? size - at : PIECE, t = micros();
    if (checking) {
        static uint8_t back[PIECE / 8];
        for (uint32_t k = 0; k < n; k += sizeof(back)) {
            uint32_t m = n - k < sizeof(back) ? n - k : sizeof(back);
            if (file.read(back, m) == (int)m && memcmp(back, media_film + at + k, m) == 0) continue;
            checking = false; // written again from here
            at += PIECE;
            return stumble("it did not come back as it was written");
        }
        at += n;
        if (at < size) return;
        file.close();
        SD.remove(FINAL);
        if (!SD.rename(PART, FINAL)) return stumble("it could not be renamed");
        speed = (uint32_t)((uint64_t)sum * 1000000 / 1024 / (took ? took : 1));
        state = FILM_ON_CARD;
        Serial.println("card: the test film is on it, and was read back without a mistake");
        test_look_at_card();
        return;
    }
    if (file.write(media_film + at, n) != n) return stumble("writing stopped");
    took += micros() - t;
    sum += n;
    at += n;
    if (at > best) best = at, tries = 0; // further than ever: a fresh start for the count
    if (at < size) return;
    file.close();
    checking = true;
    at = 0;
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
int card_film_percent(void) { return checking ? 90 + (int)((uint64_t)at * 9 / (media_film_end - media_film)) : (int)((uint64_t)at * 90 / (media_film_end - media_film)); }
bool card_film_older(void) { return older; }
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
        if (n != 8192 || (!older && memcmp(b, media_film + done, 8192) != 0)) { *same = false; break; }
        done += 8192;
    }
    if (f) f.close();
    panel_bus_give();
    free(b);
    if (!done) *same = false;
    return us ? (uint32_t)((uint64_t)done * 1000000 / 1024 / us) : 0;
}
