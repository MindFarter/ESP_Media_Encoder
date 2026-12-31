#include <Arduino.h>
#include <esp_heap_caps.h>
#include "card_film.h"
#include "hardware.h"
#include "my_player.h"
#include "pages.h"
#include "screen.h"
#include "sounds.h"
#include "test_numbers.h"
#include "tests.h"
#include "wifi_setup.h"

enum { T_BOARD, T_CARD, T_ICONS, T_BIG, T_FULL, T_CLICK, T_MP3, T_VARIABLE, T_FLAC, T_FILM, T_HANDOVER, T_SKIP, T_STREAM, TESTS };
result_t results[TESTS] = { { "Board" }, { "SD card" }, { "Icons" }, { "Large animation" }, { "Full screen animation" }, { "Button click" }, { "MP3 256" }, { "MP3 variable" },
                            { "FLAC lossless" }, { "Film from SD card" }, { "Music, then film" }, { "Pause and skip" }, { "Film over Wi-Fi" } };
const int result_count = TESTS;

static int now = -1;
static uint32_t since;
static int stage;

// ---- What the board is doing while a test runs ----
static uint32_t m_start, m_busy, m_longest;
static screen_count_t m_screen;
static void meter(void)
{
    m_start = millis();
    m_busy = m_longest = 0;
    m_screen = screen_count;
}
void tests_loop_took(uint32_t us)
{
    m_busy += us;
    if (us > m_longest) m_longest = us;
}
static uint32_t took(void) { uint32_t t = millis() - m_start; return t ? t : 1; }
static uint32_t a_second(uint32_t n) { return (uint32_t)(((uint64_t)n * 1000 + took() / 2) / took()); }
static uint32_t drawn(void) { return a_second(screen_count.pictures - m_screen.pictures); }
static uint32_t busy(void) { return m_busy / 10 / took(); }

static bool done(int verdict, const char *format, ...) __attribute__((format(printf, 2, 3)));
static bool done(int verdict, const char *format, ...)
{
    result_t *r = &results[now];
    va_list a;
    va_start(a, format);
    vsnprintf(r->text, sizeof(r->text), format, a);
    va_end(a);
    r->verdict = verdict;
    Serial.printf("TEST %s | %s | %s\n", r->name, verdict == RESULT_PASS ? "PASS" : verdict == RESULT_SKIP ? "SKIPPED" : "CHECK", r->text);
    return true;
}

// ---- The tests. Each is called again and again, and says true when it has finished ----

static bool test_board(uint32_t)
{
    unsigned psram = ESP.getPsramSize() / 1024, flash = ESP.getFlashChipSize() / 1048576;
    unsigned inside = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024, big = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    return done(psram ? RESULT_PASS : RESULT_CHECK, "%s, %u MB flash, %u KB PSRAM. Free: %u KB inside, %u KB PSRAM", ESP.getChipModel(), flash, psram, inside, big);
}

static bool test_page(uint32_t ms, int page, int want)
{
    if (!stage) { page_open(page); stage = 1; return false; }
    if (stage == 1) { // let it build before counting
        if (ms > 700) { meter(); stage = 2; }
        return false;
    }
    if (took() < 5000) return false;
    int failed, shown = test_animations(&failed);
    uint32_t average = 0, worst = 0, pictures = drawn(), load = busy(), longest = m_longest / 1000;
    unsigned inside = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
    bool good = shown == want && !failed;
    if (page == PAGE_ICONS)
        return done(good && load < 90 ? RESULT_PASS : RESULT_CHECK, "%d of %d playing, screen drawn %lu times a second, board %lu%% busy, %u KB inside left", shown, want, (unsigned long)pictures, (unsigned long)load, inside);
    page_open(PAGE_HOME); // so its memory is free for the timing
    good = good && test_unpack(page == PAGE_FULL, &average, &worst);
    uint32_t frame = page == PAGE_FULL ? 125 : 83;
    return done(good && average / 1000 < frame ? RESULT_PASS : RESULT_CHECK, "%d of %d playing%s. Unpacks in %lu ms, worst %lu ms (it has %lu). The picture changed %lu times a second, longest pause %lu ms", shown, want, good ? "" : ", NOT all right", (unsigned long)(average / 1000),
                (unsigned long)(worst / 1000), (unsigned long)frame, (unsigned long)pictures, (unsigned long)longest);
}

static bool test_card(uint32_t ms)
{
    if (!stage) {
        page_open(PAGE_HOME);
        card_try_now();
        stage = 1;
    }
    int s = card_film_state();
    if (s == FILM_COPYING && ms < 240000) {
        char t[60];
        snprintf(t, sizeof(t), "Copying the test film to the card: %d%%", card_film_percent());
        page_say(t, 0);
        return false;
    }
    if (s == FILM_NO_CARD && ms < 4000) return false;
    if (s == FILM_NO_CARD) return done(RESULT_CHECK, "%s", card_report());
    if (s != FILM_ON_CARD) return done(RESULT_CHECK, "The test film could not be copied to the card. The Monitor says why");
    bool same;
    uint32_t r = card_film_read_speed(&same), w = card_film_write_speed();
    char written[40] = "";
    if (w) snprintf(written, sizeof(written), ", writes %lu KB a second", (unsigned long)w);
    if (card_film_older()) return done(RESULT_CHECK, "The card works, but the new test film would not go on it, so the older one is used. Copy media/bunny.lvv to its films folder with your computer. Reads %lu KB a second. %s", (unsigned long)r, card_report());
    // The test film needs about 130 KB a second.
    return done(same && r > 300 ? RESULT_PASS : RESULT_CHECK, "%s. Reads %lu KB a second%s. Films need about 130. %s", same ? "Copied and checked" : "What came back was not the same", (unsigned long)r, written, card_report());
}

static bool test_sound(uint32_t ms, int which)
{
    if (!stage) {
        if (page_now() != PAGE_SOUND) page_open(PAGE_SOUND);
        page_say(sound_name[which], 0);
        sound_play(which);
        meter();
        stage = 1;
        return false;
    }
    if (which == SOUND_CLICK ? audio_is_playing() && ms < 3000 : ms < 6000 && audio_is_playing()) return false;
    uint32_t rate = sound_count.rate, heard = sound_count.heard, played = sound_count.took_ms, gaps = sound_count.gaps;
    bool ended = !audio_is_playing();
    audio_stop();
    if (sound_count.failed || !heard || !rate) return done(RESULT_CHECK, "It would not start");
    if (which == SOUND_CLICK) return done(ended && heard > rate / 10 ? RESULT_PASS : RESULT_CHECK, "%lu samples at %lu Hz", (unsigned long)heard, (unsigned long)rate);
    bool good = !ended && gaps < 3 && played > 5000;
    return done(good ? RESULT_PASS : RESULT_CHECK, "%lu Hz, played %lu.%lu s, %lu gaps", (unsigned long)rate, (unsigned long)(played / 1000), (unsigned long)(played % 1000 / 100), (unsigned long)gaps);
}

static uint32_t f_now, f_late, f_unpack, f_copy;
static char f_id[16], f_name[64];

static bool find(bool on_card, uint32_t ms, uint32_t wait, bool *gave_up)
{
    *gave_up = false;
    if (test_find_film(on_card, f_id, f_name)) return true;
    *gave_up = ms > wait;
    return false;
}

static bool watch_film(uint32_t ms, bool on_card)
{
    test_film_t f;
    test_film(&f);
    if (!stage) {
        bool gave_up;
        if (!find(on_card, ms, 15000, &gave_up)) return gave_up ? done(RESULT_CHECK, on_card ? "The film is on the card, but the player did not list it" : "No film in the Library fits a 320 x 240 screen") : false;
        page_open(PAGE_FILM);
        lvv_player_play(f_id, 0);
        since = millis();
        stage = 1;
        return false;
    }
    if (stage == 1) {
        if (f.active && strcmp(f.id, f_id) == 0 && !f.loading && f.now_ms > 1000) { // not the film before it, still closing
            f_now = f.now_ms;
            f_late = f.late;
            f_unpack = f.unpack_us;
            f_copy = f.copy_us;
            meter();
            stage = 2;
        } else if (ms > 15000) return done(RESULT_CHECK, "It did not start");
        return false;
    }
    if (f.active && took() < 12000) return false;
    if (!f.active) return done(RESULT_CHECK, "It stopped after %lu seconds", (unsigned long)(took() / 1000));
    int32_t off = (int32_t)(f.now_ms - f_now) - (int32_t)took();
    uint32_t late = f.late - f_late;
    bool good = abs(off) < 600 && f.sound && late < 10;
    char wifi[24] = "";
    uint32_t n = screen_count.pictures - m_screen.pictures;
    if (!n) n = 1;
    uint32_t copy = (f.copy_us - f_copy) / n / 1000, sent = (screen_count.sent_us - m_screen.sent_us) / n / 1000, all = m_busy / n / 1000;
    char each[90];
    snprintf(each, sizeof(each), ". Each picture: unpack %lu ms, copy %lu, draw %lu, send %lu", (unsigned long)((f.unpack_us - f_unpack) / n / 1000), (unsigned long)copy, (unsigned long)(all > copy + sent ? all - copy - sent : 0), (unsigned long)sent);
    if (!on_card) snprintf(wifi, sizeof(wifi), ", Wi-Fi %d dBm", wifi_setup_signal());
    return done(good ? RESULT_PASS : RESULT_CHECK, "%s: %lu pictures a second, %lu skipped, sound %s, %lu.%lu s in hand, %lu%% busy%s%s%s", f_name, (unsigned long)drawn(), (unsigned long)late, f.sound ? "on" : "OFF",
                (unsigned long)(f.ahead_ms / 1000), (unsigned long)(f.ahead_ms % 1000 / 100), (unsigned long)busy(), wifi, abs(off) < 600 ? "" : ", NOT keeping time", each);
}

static bool test_film_card(uint32_t ms)
{
    if (card_film_state() != FILM_ON_CARD) return done(RESULT_SKIP, "Needs the SD card");
    return watch_film(ms, true);
}

static bool test_handover(uint32_t ms)
{
    if (card_film_state() != FILM_ON_CARD) return done(RESULT_SKIP, "Needs the SD card");
    test_film_t f;
    test_film(&f);
    if (!stage) { lvv_player_stop(); stage = 1; return false; }
    if (stage == 1) {
        if (f.active || f.sound) return ms > 5000 ? done(RESULT_CHECK, "The film did not stop") : false;
        sound_play(SOUND_MP3);
        since = millis();
        stage = 2;
        return false;
    }
    if (stage == 2) {
        if (ms < 2500) return false;
        if (!audio_is_playing()) return done(RESULT_CHECK, "The music did not play after a film");
        lvv_player_play(f_id, 0);
        since = millis();
        stage = 3;
        return false;
    }
    if (f.sound && !f.loading && f.now_ms > 1500) return done(audio_is_playing() ? RESULT_CHECK : RESULT_PASS, audio_is_playing() ? "Both played at once" : "The music stopped, and the film took over the sound chip");
    return ms > 10000 ? done(RESULT_CHECK, "The film did not get the sound chip") : false;
}

static bool test_skip(uint32_t ms)
{
    if (card_film_state() != FILM_ON_CARD) return done(RESULT_SKIP, "Needs the SD card");
    test_film_t f;
    test_film(&f);
    if (!stage) {
        if (!f.active) return done(RESULT_CHECK, "No film was playing");
        lvv_player_pause(true);
        stage = 1;
        return false;
    }
    if (stage == 1) { if (ms > 700) { f_now = f.now_ms; stage = 2; } return false; }
    if (stage == 2) {
        if (ms < 2000) return false;
        if (f.now_ms > f_now + 100) return done(RESULT_CHECK, "Pause did not hold it still");
        lvv_player_pause(false);
        lvv_player_skip(15);
        since = millis();
        stage = 3;
        return false;
    }
    if (f.active && !f.loading && f.now_ms > f_now + 17000) { // and it is still playing from there
        lvv_player_stop();
        return done(RESULT_PASS, "Paused, skipped 15 seconds on, and carried on playing");
    }
    if (ms < 15000) return false;
    lvv_player_stop();
    return done(RESULT_CHECK, "It did not skip");
}

static bool test_stream(uint32_t ms)
{
    if (stage) return watch_film(ms, false);
    if (!wifi_setup_saved()) return done(RESULT_SKIP, "Tap Wi-Fi at the top of the home page first, then test again");
    test_film_t f;
    test_film(&f);
    if (!wifi_setup_online()) return ms > 15000 ? done(RESULT_CHECK, "%s", wifi_setup_say()) : false;
    if (f.bad_code) return done(RESULT_CHECK, "The computer does not know this board. Compile it again on the computer with the Library");
    if (!f.computer) return ms > 15000 ? done(RESULT_CHECK, "On your Wi-Fi, but no answer from the computer. Is the encoder running on it?") : false;
    return watch_film(ms, false);
}

// ---- One after another ----

static bool step(uint32_t ms)
{
    switch (now) {
    case T_BOARD: return test_board(ms);
    case T_ICONS: return test_page(ms, PAGE_ICONS, 11);
    case T_BIG: return test_page(ms, PAGE_BIG, 1);
    case T_FULL: return test_page(ms, PAGE_FULL, 1);
    case T_CARD: return test_card(ms);
    case T_CLICK: return test_sound(ms, SOUND_CLICK);
    case T_MP3: return test_sound(ms, SOUND_MP3);
    case T_VARIABLE: return test_sound(ms, SOUND_VARIABLE);
    case T_FLAC: return test_sound(ms, SOUND_FLAC);
    case T_FILM: return test_film_card(ms);
    case T_HANDOVER: return test_handover(ms);
    case T_SKIP: return test_skip(ms);
    default: return test_stream(ms);
    }
}

static void begin(int n)
{
    now = n;
    stage = 0;
    since = millis();
    if (n >= TESTS) return;
    char t[60];
    snprintf(t, sizeof(t), "Testing %d of %d: %s", n + 1, TESTS, results[n].name);
    page_say(t, 0);
}

void tests_start(void)
{
    for (int i = 0; i < TESTS; i++) results[i].verdict = RESULT_NONE, results[i].text[0] = 0;
    begin(0);
}

void tests_stop(void)
{
    now = -1;
    audio_stop();
    lvv_player_stop();
    page_say("", 0);
}

void tests_print(void)
{
    if (results[0].verdict == RESULT_NONE) return;
    Serial.println("\n===== VideoTestUI v4: copy from here =====");
    for (const result_t &r : results)
        if (r.verdict != RESULT_NONE) Serial.printf("%s | %s | %s\n", r.name, r.verdict == RESULT_PASS ? "PASS" : r.verdict == RESULT_SKIP ? "SKIPPED" : "CHECK", r.text);
    Serial.println("===== to here =====\n");
}

bool tests_running(void) { return now >= 0; }

void tests_poll(void)
{
    if (now < 0 || !step(millis() - since)) return;
    begin(now + 1);
    if (now < TESTS) return;
    tests_stop();
    page_open(PAGE_RESULTS);
}
