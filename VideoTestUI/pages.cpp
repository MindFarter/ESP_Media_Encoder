#include <Arduino.h>
#include "card_film.h"
#include "hardware.h"
#include "my_player.h"
#include "pages.h"
#include "sounds.h"
#include "src/ui/ui.h"
#include "test_numbers.h"
#include "tests.h"
#include "wifi_setup.h"

#define BACK   0x141414
#define TILE   0x26282c
#define YELLOW 0xffcc14
#define GREY   0xb4b6ba

lv_obj_t *ui_HomeIcons, *ui_HomeBig, *ui_HomeFilm, *ui_HomeStream, *ui_HomeSound, *ui_HomeResults;
lv_obj_t *ui_Fish10, *ui_Fish16, *ui_Fish24, *ui_Fish32, *ui_Fish50, *ui_Rocket, *ui_Robot, *ui_Party, *ui_Whale, *ui_Bell, *ui_Plant;
lv_obj_t *ui_BigFish, *ui_FullScreen, *ui_FilmPanel;

static int page = -1;
static lv_obj_t *film_page, *film_home, *message, *message_text, *status, *qr, *password, *chip_card, *chip_wifi;
static uint32_t message_at, message_ms;
static bool want_card_film, card_film_on, then_stream;
// How the Wi-Fi password is given: not chosen yet, on a phone, or on this screen
enum { WIFI_CHOOSE, WIFI_PHONE, WIFI_LIST, WIFI_KEYS };
static int wifi_way;
static char wifi_name[33];

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t colour)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t colour)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, uint32_t colour, lv_event_cb_t does, intptr_t which)
{
    lv_obj_t *b = box(parent, x, y, w, h, colour);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(colour == YELLOW ? 0xd6a800 : 0x44474e), LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, does, LV_EVENT_CLICKED, (void *)which);
    return b;
}

static void go_home(lv_event_t *) { page_open(PAGE_HOME); }

static lv_obj_t *home_button(lv_obj_t *parent)
{
    lv_obj_t *b = button(parent, 6, 6, 76, 36, TILE, go_home, 0);
    lv_obj_center(label(b, LV_SYMBOL_HOME " Home", &lv_font_montserrat_14, 0xffffff));
    return b;
}

// Where an animation goes. Its name is all my_animations.cpp needs.
static lv_obj_t *place(lv_obj_t *parent, int middle_x, int middle_y, int size)
{
    lv_obj_t *o = box(parent, middle_x - size / 2, middle_y - size / 2, size, size, BACK);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return o;
}

// ---- Home ----

static void test_all(lv_event_t *) { tests_start(); }

static void tile_pressed(lv_event_t *e)
{
    int which = (int)(intptr_t)lv_event_get_user_data(e);
    sound_play(SOUND_CLICK); // a button sound, as in a finished design
    if (which == PAGE_FILM) {
        int s = card_film_state();
        if (s == FILM_NO_CARD) return page_open(PAGE_CARD);
        if (s == FILM_COPYING) return page_say("Still copying the test film to the card", 4000);
        want_card_film = s == FILM_ON_CARD;
    }
    if (which == PAGE_WIFI) then_stream = false;
    if (which == PAGE_STREAM && !wifi_setup_saved()) { // the Wi-Fi first, then straight on to the film
        then_stream = true;
        which = PAGE_WIFI;
    }
    page_open(which);
}

static void build_home(lv_obj_t *s)
{
    lv_obj_t *c = button(s, 6, 4, 152, 32, TILE, tile_pressed, PAGE_CARD), *w = button(s, 162, 4, 152, 32, TILE, tile_pressed, PAGE_WIFI);
    chip_card = label(c, "SD card", &lv_font_montserrat_14, 0xffffff);
    chip_wifi = label(w, "Wi-Fi", &lv_font_montserrat_14, 0xffffff);
    lv_obj_center(chip_card);
    lv_obj_center(chip_wifi);
    static const struct { const char *name; int page; lv_obj_t **on; } tiles[] = {
        { "Icons", PAGE_ICONS, &ui_HomeIcons }, { "Large", PAGE_BIG, &ui_HomeBig }, { "Sounds", PAGE_SOUND, &ui_HomeSound },
        { "SD film", PAGE_FILM, &ui_HomeFilm }, { "Stream", PAGE_STREAM, &ui_HomeStream }, { "Results", PAGE_RESULTS, &ui_HomeResults },
    };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *t = button(s, 6 + i % 3 * 104, 40 + i / 3 * 77, 100, 73, TILE, tile_pressed, tiles[i].page);
        *tiles[i].on = place(t, 50, 28, 50);
        lv_obj_align(label(t, tiles[i].name, &lv_font_montserrat_14, 0xffffff), LV_ALIGN_BOTTOM_MID, 0, -3);
    }
    lv_obj_t *b = button(s, 6, 196, 308, 40, YELLOW, test_all, 0);
    lv_obj_center(label(b, LV_SYMBOL_PLAY "  Test everything", &lv_font_montserrat_16, 0x141414));
}

// ---- Icons and large animations ----

static void build_icons(lv_obj_t *s)
{
    lv_obj_align(label(s, "Icons, 10 to 50 pixels", &lv_font_montserrat_14, GREY), LV_ALIGN_TOP_RIGHT, -10, 15);
    static const struct { lv_obj_t **on; int x, size; const char *name; } fish[] = { { &ui_Fish10, 30, 10, "10" }, { &ui_Fish16, 80, 16, "16" }, { &ui_Fish24, 138, 24, "24" }, { &ui_Fish32, 202, 32, "32" }, { &ui_Fish50, 278, 50, "50" } };
    for (auto &f : fish) {
        *f.on = place(s, f.x, 78, f.size);
        lv_obj_t *l = label(s, f.name, &lv_font_montserrat_12, GREY);
        lv_obj_align(l, LV_ALIGN_TOP_MID, f.x - 160, 108);
    }
    lv_obj_t **others[] = { &ui_Rocket, &ui_Robot, &ui_Party, &ui_Whale, &ui_Bell, &ui_Plant };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *t = box(s, 6 + i * 52, 146, 48, 62, TILE);
        lv_obj_set_style_radius(t, 10, 0);
        lv_obj_add_flag(t, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        *others[i] = place(t, 24, 31, 50);
    }
}

static void other_big(lv_event_t *) { page_open(page == PAGE_BIG ? PAGE_FULL : PAGE_BIG); }

static void build_big(lv_obj_t *s)
{
    ui_BigFish = place(s, 206, 120, 200);
    lv_obj_t *l = label(s, "200 x 200\nTap for\nfull screen", &lv_font_montserrat_14, GREY);
    lv_obj_set_pos(l, 10, 90);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s, other_big, LV_EVENT_CLICKED, NULL);
}

static void build_full(lv_obj_t *s)
{
    ui_FullScreen = box(s, 0, 0, 320, 240, BACK);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s, other_big, LV_EVENT_CLICKED, NULL);
}

// ---- Sounds ----

static void sound_pressed(lv_event_t *e) { sound_play((int)(intptr_t)lv_event_get_user_data(e)); }
static void sound_stop(lv_event_t *) { audio_stop(); }

static void build_sound(lv_obj_t *s)
{
    for (int i = 0; i < SOUNDS; i++) {
        lv_obj_t *b = button(s, 6 + i % 2 * 156, 52 + i / 2 * 60, 152, 54, TILE, sound_pressed, i);
        lv_obj_center(label(b, sound_name[i], &lv_font_montserrat_14, 0xffffff));
    }
    lv_obj_t *b = button(s, 238, 6, 76, 36, TILE, sound_stop, 0);
    lv_obj_center(label(b, LV_SYMBOL_STOP " Stop", &lv_font_montserrat_14, 0xffffff));
    status = label(s, "", &lv_font_montserrat_14, GREY);
    lv_obj_align(status, LV_ALIGN_TOP_MID, 0, 180);
}

// ---- Wi-Fi ----

static lv_obj_t *words(lv_obj_t *s, const char *text, int y, uint32_t colour)
{
    lv_obj_t *l = label(s, text, &lv_font_montserrat_14, colour);
    lv_obj_set_width(l, 304);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(l, 8, y);
    return l;
}

static void wifi_go(lv_event_t *e)
{
    wifi_way = (int)(intptr_t)lv_event_get_user_data(e);
    page_open(PAGE_WIFI);
}

static void network_pressed(lv_event_t *e)
{
    strlcpy(wifi_name, wifi_setup_network((int)(intptr_t)lv_event_get_user_data(e)), sizeof(wifi_name));
    wifi_way = WIFI_KEYS;
    page_open(PAGE_WIFI);
}

static void keys_done(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) wifi_setup_join(wifi_name, lv_textarea_get_text(password));
    wifi_way = WIFI_CHOOSE; // which also shows how the joining goes
    page_open(PAGE_WIFI);
}

static void build_wifi(lv_obj_t *s)
{
    if (wifi_way == WIFI_CHOOSE) {
        status = words(s, "", 54, 0xffffff);
        lv_obj_t *p = button(s, 6, 128, 152, 72, YELLOW, wifi_go, WIFI_PHONE), *t = button(s, 162, 128, 152, 72, TILE, wifi_go, WIFI_LIST);
        lv_obj_center(label(p, "Use my phone", &lv_font_montserrat_16, 0x141414));
        lv_obj_center(label(t, "Use this screen", &lv_font_montserrat_16, 0xffffff));
        lv_obj_set_pos(label(s, "How would you like to type the password?", &lv_font_montserrat_12, GREY), 8, 208);
    } else if (wifi_way == WIFI_PHONE) {
        qr = lv_qrcode_create(s);
        lv_qrcode_set_size(qr, 132);
        lv_qrcode_set_dark_color(qr, lv_color_black());
        lv_qrcode_set_light_color(qr, lv_color_white());
        lv_obj_set_style_border_color(qr, lv_color_white(), 0);
        lv_obj_set_style_border_width(qr, 8, 0);
        lv_obj_set_pos(qr, 8, 52);
        lv_obj_add_flag(qr, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *l = label(s, "1. Point your phone's\n    camera at the square\n\n2. Tap to join\n\n3. Choose your Wi-Fi on\n    the page that opens.\n    No page? Open\n    192.168.4.1", &lv_font_montserrat_12, 0xffffff);
        lv_obj_set_pos(l, 168, 52);
        status = words(s, "Looking for networks...", 204, YELLOW);
    } else if (wifi_way == WIFI_LIST) {
        lv_obj_align(label(s, "Tap your Wi-Fi", &lv_font_montserrat_16, YELLOW), LV_ALIGN_TOP_RIGHT, -12, 14);
        status = words(s, "Looking for networks...", 110, 0xffffff);
    } else {
        lv_obj_t *l = label(s, wifi_name, &lv_font_montserrat_14, YELLOW);
        lv_obj_set_width(l, 220);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(l, 92, 15);
        password = lv_textarea_create(s);
        lv_textarea_set_one_line(password, true);
        lv_textarea_set_max_length(password, 63);
        lv_textarea_set_placeholder_text(password, "Password, then tap the tick");
        lv_obj_set_pos(password, 6, 46);
        lv_obj_set_size(password, 308, 38);
        lv_obj_t *k = lv_keyboard_create(s);
        lv_obj_set_size(k, 320, 152);
        lv_obj_align(k, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_keyboard_set_textarea(k, password);
        lv_obj_add_event_cb(k, keys_done, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(k, keys_done, LV_EVENT_CANCEL, NULL);
    }
}

static void list_networks(void)
{
    lv_obj_t *s = lv_screen_active();
    int n = wifi_setup_look();
    lv_label_set_text(status, n ? "" : "No networks were found.\nGo Home and try again.");
    if (!n) return;
    lv_obj_t *list = box(s, 0, 48, 320, 192, BACK);
    lv_obj_add_flag(list, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    for (int i = 0; i < n; i++) {
        lv_obj_t *b = button(list, 0, 0, 308, 40, TILE, network_pressed, i), *l = label(b, wifi_setup_network(i), &lv_font_montserrat_16, 0xffffff);
        lv_obj_set_width(l, 284);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 12, 0);
    }
}

static void tell(const char *text)
{
    if (status && strcmp(lv_label_get_text(status), text) != 0) lv_label_set_text(status, text);
}

static void poll_wifi(void)
{
    static uint32_t joined;
    static bool was_online;
    bool online = wifi_setup_online();
    if (wifi_way == WIFI_LIST) {
        static lv_obj_t *looked;
        if (looked == status) return;
        looked = status;
        lv_refr_now(NULL); // show the words first: looking takes a few seconds
        list_networks();
        return;
    }
    if (wifi_way == WIFI_KEYS) return;
    if (wifi_way == WIFI_PHONE) {
        if (lv_obj_has_flag(qr, LV_OBJ_FLAG_HIDDEN)) {
            lv_refr_now(NULL);
            wifi_setup_open();
            lv_qrcode_update(qr, wifi_setup_code(), strlen(wifi_setup_code()));
            lv_obj_remove_flag(qr, LV_OBJ_FLAG_HIDDEN);
        }
        tell(wifi_setup_say());
        if (!online) { joined = 0; return; }
        if (!joined) joined = millis() | 1;
        if (millis() - joined < 1500) return; // long enough for the phone to get its last page
        joined = 0;
        wifi_way = WIFI_CHOOSE;
        page_open(PAGE_WIFI); // this closes the board's own network
        return;
    }
    tell(wifi_setup_say());
    if (online && !was_online) page_say("Wi-Fi joined", 4000);
    was_online = online;
    if (online && then_stream) {
        then_stream = false;
        page_open(PAGE_STREAM);
    }
}

// ---- The SD card ----

static void card_again(lv_event_t *)
{
    tell("Looking at the card...");
    lv_refr_now(NULL);
    card_try_now();
}

static void build_card(lv_obj_t *s)
{
    lv_obj_align(label(s, "SD card", &lv_font_montserrat_16, YELLOW), LV_ALIGN_TOP_RIGHT, -12, 14);
    status = words(s, "", 60, 0xffffff);
    lv_obj_t *b = button(s, 60, 180, 200, 48, YELLOW, card_again, 0);
    lv_obj_center(label(b, LV_SYMBOL_REFRESH "  Look again", &lv_font_montserrat_16, 0x141414));
}

// ---- Streaming ----

static void build_stream(lv_obj_t *s)
{
    status = words(s, "", 90, 0xffffff);
}

static void poll_stream(void)
{
    test_film_t f;
    test_film(&f);
    char id[16], name[64];
    if (wifi_setup_online() && f.computer && test_find_film(false, id, name)) return page_open(PAGE_FILM);
    tell(!wifi_setup_online() ? wifi_setup_say()
        : f.bad_code ? "Your computer does not know this board.\n\nCompile and flash this again on that same computer."
        : f.computer ? "Connected to your computer.\n\nThere is no film in its Library for this screen yet."
        : "On your Wi-Fi. Looking for your computer...\n\nRun start_streaming.py on it, and leave it open.");
}

// ---- Results ----

static void build_results(lv_obj_t *s)
{
    lv_obj_align(label(s, "Results", &lv_font_montserrat_16, YELLOW), LV_ALIGN_TOP_RIGHT, -12, 14);
    lv_obj_t *list = box(s, 0, 48, 320, 192, BACK);
    lv_obj_add_flag(list, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(list, 6, 0);
    lv_obj_set_style_pad_row(list, 6, 0);
    bool any = false;
    for (int i = 0; i < result_count; i++) {
        const result_t *r = &results[i];
        if (r->verdict == RESULT_NONE) continue;
        any = true;
        static const char *const words[] = { "", LV_SYMBOL_OK " PASS", LV_SYMBOL_WARNING " CHECK", "SKIPPED" };
        static const uint32_t colours[] = { 0, 0x5fd38d, 0xff9f43, GREY };
        lv_obj_t *row = box(list, 0, 0, 308, LV_SIZE_CONTENT, TILE);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_all(row, 8, 0);
        label(row, r->name, &lv_font_montserrat_14, 0xffffff);
        lv_obj_align(label(row, words[r->verdict], &lv_font_montserrat_14, colours[r->verdict]), LV_ALIGN_TOP_RIGHT, 0, 0);
        lv_obj_t *l = label(row, r->text, &lv_font_montserrat_12, GREY);
        lv_obj_set_width(l, 292);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_pos(l, 0, 20);
    }
    if (!any) lv_obj_center(label(s, "Nothing yet.\nTap Test everything on the home page.", &lv_font_montserrat_14, GREY));
}

// ---- Moving between pages ----

void page_open(int to)
{
    if (page == PAGE_WIFI && (to != PAGE_WIFI || wifi_way == WIFI_CHOOSE)) wifi_setup_close();
    if (to != PAGE_WIFI) wifi_way = WIFI_CHOOSE;
    if (page == PAGE_FILM && to != PAGE_FILM) { lvv_player_stop(); card_film_on = false; }
    if (page == PAGE_SOUND && to != PAGE_SOUND) audio_stop();
    if (to == PAGE_HOME) then_stream = false;
    lv_obj_t *old = lv_screen_active();
    lv_obj_t **on[] = { &ui_HomeIcons, &ui_HomeBig, &ui_HomeFilm, &ui_HomeStream, &ui_HomeSound, &ui_HomeResults, &ui_Fish10, &ui_Fish16, &ui_Fish24, &ui_Fish32, &ui_Fish50,
                        &ui_Rocket, &ui_Robot, &ui_Party, &ui_Whale, &ui_Bell, &ui_Plant, &ui_BigFish, &ui_FullScreen };
    for (auto &o : on) *o = NULL;
    status = qr = password = chip_card = chip_wifi = NULL;
    page = to;
    lv_obj_t *s = film_page;
    if (to != PAGE_FILM) {
        s = lv_obj_create(NULL);
        lv_obj_remove_style_all(s);
        lv_obj_set_style_bg_color(s, lv_color_hex(BACK), 0);
        lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
        switch (to) {
        case PAGE_ICONS: build_icons(s); break;
        case PAGE_BIG: build_big(s); break;
        case PAGE_FULL: build_full(s); break;
        case PAGE_SOUND: build_sound(s); break;
        case PAGE_STREAM: build_stream(s); break;
        case PAGE_RESULTS: build_results(s); tests_print(); break;
        case PAGE_WIFI: build_wifi(s); break;
        case PAGE_CARD: build_card(s); break;
        default: build_home(s); break;
        }
        if (to != PAGE_HOME) home_button(s);
    }
    lv_screen_load(s);
    if (old && old != film_page && old != s) lv_obj_delete_async(old); // the button that was pressed may be on it
}

int page_now(void) { return page; }

void page_say(const char *text, uint32_t ms)
{
    message_at = millis();
    message_ms = ms;
    if (strcmp(lv_label_get_text(message_text), text) != 0) lv_label_set_text(message_text, text);
    if (text[0]) lv_obj_remove_flag(message, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(message, LV_OBJ_FLAG_HIDDEN);
}

static void message_pressed(lv_event_t *)
{
    if (!tests_running()) return page_say("", 0);
    tests_stop();
    page_open(PAGE_RESULTS);
}

void pages_begin(void)
{
    film_page = lv_obj_create(NULL);
    lv_obj_remove_style_all(film_page);
    lv_obj_set_style_bg_color(film_page, lv_color_hex(0), 0);
    lv_obj_set_style_bg_opa(film_page, LV_OPA_COVER, 0);
    ui_FilmPanel = box(film_page, 0, 0, 320, 240, 0);
    film_home = button(film_page, 6, 198, 76, 36, YELLOW, go_home, 0);
    lv_obj_center(label(film_home, LV_SYMBOL_HOME " Home", &lv_font_montserrat_14, 0x141414));

    message = button(lv_layer_top(), 0, 218, 320, 22, YELLOW, message_pressed, 0);
    lv_obj_set_style_radius(message, 0, 0);
    message_text = label(message, "", &lv_font_montserrat_12, 0x141414);
    lv_obj_set_width(message_text, 312);
    lv_obj_set_style_text_align(message_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(message_text, LV_LABEL_LONG_DOT);
    lv_obj_center(message_text);
    lv_obj_add_flag(message, LV_OBJ_FLAG_HIDDEN);
    page_open(PAGE_HOME);
}

void pages_poll(void)
{
    if (message_ms && millis() - message_at > message_ms) { page_say("", 0); message_ms = 0; }
    static uint32_t last, printed;
    if (millis() - last < 200) return;
    last = millis();
    if (page == PAGE_STREAM) return poll_stream();
    if (page == PAGE_WIFI) return poll_wifi();
    if (page != PAGE_RESULTS) printed = millis();
    else if (millis() - printed > 10000) { printed = millis(); tests_print(); } // so a Monitor opened late still sees them
    char t[90] = "";
    if (page == PAGE_FILM) {
        test_film_t f;
        test_film(&f);
        char id[16], name[64];
        static uint32_t since;
        if (want_card_film && !f.active && test_find_film(true, id, name)) { want_card_film = false; card_film_on = true; since = millis() + 2000; lvv_player_play(id, 0); }
        // Back, or the end of the film, goes to where it was started from.
        else if (f.active) since = millis(); // it is off for a moment while it skips
        else if (card_film_on && !tests_running() && (int32_t)(millis() - since) > 700) { page_open(PAGE_HOME); return; }
        // The player's own buttons need the room while a film is on.
        if (f.active) lv_obj_add_flag(film_home, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(film_home, LV_OBJ_FLAG_HIDDEN);
    } else if (page == PAGE_HOME) {
        int c = card_film_state();
        if (c == FILM_COPYING) snprintf(t, sizeof(t), "Card: copying %d%%", card_film_percent());
        else snprintf(t, sizeof(t), "Card: %s", c == FILM_ON_CARD ? "ready" : c == FILM_FAILED ? "problem" : "not found");
        if (strcmp(lv_label_get_text(chip_card), t) != 0) lv_label_set_text(chip_card, t);
        const char *w = wifi_setup_online() ? LV_SYMBOL_WIFI " Wi-Fi: on" : wifi_setup_saved() ? LV_SYMBOL_WIFI " Wi-Fi: joining" : LV_SYMBOL_WIFI " Set up Wi-Fi";
        if (strcmp(lv_label_get_text(chip_wifi), w) != 0) lv_label_set_text(chip_wifi, w);
        return;
    } else if (page == PAGE_CARD) {
        int c = card_film_state();
        if (c == FILM_COPYING) snprintf(t, sizeof(t), "Copying the test film: %d%%", card_film_percent());
        else return tell(card_report());
    } else if (page == PAGE_SOUND && audio_is_playing() && sound_count.rate) {
        snprintf(t, sizeof(t), "Playing at %lu Hz, %lu gaps", (unsigned long)sound_count.rate, (unsigned long)sound_count.gaps);
    }
    tell(t);
}
