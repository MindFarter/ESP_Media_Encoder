#include "lvv_player.h"

/* Four things happen at once here:
 *   net    fetches the film into `ring` from the computer or the SD card, sends the "what am I doing" line, and takes orders
 *   play   unpacks records from `ring` when the clock says so
 *   sound  feeds the sound chip from `pcm`. What it has played is the clock, so sound never stutters for a picture
 *   LVGL   copies finished pictures and draws the buttons, inside lvv_player_run() */

#ifdef ESP_PLATFORM

#ifdef ARDUINO
#include <Arduino.h> /* has to come before the network headers, which define names it also uses */
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <esp_heap_caps.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <unistd.h>

#ifndef LVV_NO_SOUND
#include <driver/i2s_std.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_reg.h>
#include <soc/gpio_sig_map.h>
#endif

/* LCD Wizard's own code, when the project has these parts. Weak, so a project without them still builds.
 * The bus lock matters most: the card can be on the same wires as the screen, and only one may talk at a time. */
#ifdef __cplusplus
extern "C" {
#endif
void panel_bus_take(void) __attribute__((weak));
void panel_bus_give(void) __attribute__((weak));
bool card_present(void) __attribute__((weak));
bool card_going(void) __attribute__((weak));
uint32_t card_rev(void) __attribute__((weak));
bool audio_is_playing(void) __attribute__((weak));
void audio_stop(void) __attribute__((weak));
#ifdef __cplusplus
}
#endif

#define LVV_FILMS 50
#define LVV_CARD_MOST 0x70000000u /* 1.8 GB. Places in a file are signed 32-bit numbers here */
#define LVV_PCM 24576u          /* sound waiting to be played, in left and right pairs. */
#define LVV_CHUNK 256           /* pairs handed to the sound chip at a time */
#define LVV_LAG (6 * 240 + LVV_CHUNK) /* pairs that are taken but not heard yet */
#define LVV_READY_MS 1500       /* have this much before starting */

typedef struct { char id[16], name[64]; uint32_t length_ms, at_ms; } lvv_film_t;
typedef struct { char what, id[16]; int32_t n; } lvv_order_t;
typedef struct { char id[16], file[80]; uint32_t length_ms, at_ms; uint16_t w, h; } lvv_card_t;
enum { LVV_NO_WIFI, LVV_LOOKING, LVV_READY, LVV_BAD_CODE, LVV_NO_MEMORY, LVV_NO_FILM, LVV_CARD_GONE, LVV_BAD_FILM }; /* from LVV_NO_MEMORY on, shown for a few seconds */
enum { LVV_HTTP, LVV_HEAD, LVV_HEAD_REST, LVV_RECORD, LVV_DATA };

static struct {
    lvv_player_setup_t setup;
    QueueHandle_t orders;
    SemaphoreHandle_t lock; /* films and pcm */
    TaskHandle_t play;
    char id[13];

    /* net */
    struct in_addr computer;
    bool found;
    int sock, stage, fails;
    uint8_t *into;
    uint32_t need, got;
    uint8_t head[LVV_HEAD_MOST];
    uint32_t head_size;
    uint32_t w_at;      /* where the next record goes in ring */
    uint32_t claim;     /* room taken by the record that is arriving */
    uint32_t last_kind, last_at; /* newest whole record, to carry on after a break */
    bool catching_up;
    int64_t heard_from, asked, listed, retry_at;
    volatile int status;
    volatile uint32_t received_ms;
    volatile bool complete;
    char film[16];
    uint32_t start_ms;
    int64_t problem_at;

    /* the SD card */
    lvv_card_t *cards, *card; /* what is on it, and the one that is playing */
    uint32_t card_count, card_seen;
    const char *card_root;
    int64_t card_looked;
    int file;
    volatile bool card_busy, card_listing, card_out;

    /* the film */
    lvv_t *f;
    uint8_t *ring;
    uint32_t ring_size, r_at;
    volatile uint32_t used;
    volatile bool active, quit, playing, paused, waiting, ended, lost;
    volatile uint32_t now_ms, length_ms, late;
    volatile int32_t volume;

    /* sound */
    int16_t *pcm, *spare;
    volatile uint32_t pushed, taken, base_ms;
    volatile bool sound_wanted, sound_open, sound_failed;

    /* handing pictures to LVGL: 0 play has it, 1 ready, 2 LVGL is copying */
    volatile int picture;
    volatile bool no_room;       /* LVGL had no memory for its copy */
    uint16_t x1[64], x2[64];

    /* LVGL */
    lvv_film_t *films, *incoming;
    volatile uint32_t film_count, films_version;
    uint32_t shown_version;
    uint16_t *front;
    size_t front_size;
    lv_image_dsc_t image;
    uint32_t *room;              /* two rows, for enlarging */
    lvv_fit_t fit;
    uint16_t film_w, film_h;     /* what fit was worked out for */
    bool fit_full;
    uint32_t unpack_us, copy_us; /* time spent since the start, to see what a board spends its time on */
    volatile bool full;          /* fill the panel, even if the edges are cut off */
    volatile bool again;         /* draw the same picture again, at its new size */
    lv_obj_t *root, *screen, *list, *top, *middle, *bar, *note, *title, *time, *loud, *play_button, *full_button, *track, *line, *knob;
    uint32_t touched, held;      /* when a finger was last seen, and when it let go of the line */
    int32_t held_ms;             /* where on the line it is or was, or -1 */
    volatile unsigned panel_w, panel_h;
} lvv_p;

#define LVV_WASTE 4000 /* pixels that may be drawn for nothing to save a piece */

static void *lvv_big(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static bool lvv_swap(volatile int *v, int from, int to) { return __atomic_compare_exchange_n(v, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); }
static uint32_t lvv_word(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- Sound ---- */

#ifdef LVV_NO_SOUND
#ifndef LVV_OWN_SOUND
static bool lvv_sound_open(int rate) { (void)rate; return false; }
static bool lvv_sound_write(const int16_t *pairs, size_t n) { (void)pairs; (void)n; return false; }
static void lvv_sound_close(void) {}
#else /* you supply these three, for a sound chip that needs its own setup */
bool lvv_sound_open(int rate);
bool lvv_sound_write(const int16_t *pairs, size_t n);
void lvv_sound_close(void);
#endif
#else
static i2s_chan_handle_t lvv_i2s;
static uint32_t lvv_pin_was[3];

/* The pins may belong to LCD Wizard's own music player. Remember what drove them, and give them back afterwards. */
static bool lvv_sound_open(int rate)
{
    const int pins[3] = { lvv_p.setup.bclk, lvv_p.setup.lrclk, lvv_p.setup.din };
    if (pins[0] < 0) return false;
    for (int i = 0; i < 3; i++) lvv_pin_was[i] = REG_READ(GPIO_FUNC0_OUT_SEL_CFG_REG + 4 * pins[i]);
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    if (i2s_new_channel(&channel, &lvv_i2s, NULL) != ESP_OK) return false;
    i2s_std_config_t c;
    memset(&c, 0, sizeof(c));
    i2s_std_clk_config_t clock = I2S_STD_CLK_DEFAULT_CONFIG((uint32_t)rate);
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    c.clk_cfg = clock;
    c.slot_cfg = slot;
    c.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    c.gpio_cfg.bclk = (gpio_num_t)pins[0];
    c.gpio_cfg.ws = (gpio_num_t)pins[1];
    c.gpio_cfg.dout = (gpio_num_t)pins[2];
    c.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(lvv_i2s, &c) == ESP_OK && i2s_channel_enable(lvv_i2s) == ESP_OK) return true;
    i2s_del_channel(lvv_i2s);
    return false;
}

static bool lvv_sound_write(const int16_t *pairs, size_t n)
{
    size_t done;
    return i2s_channel_write(lvv_i2s, pairs, n * 4, &done, 500) == ESP_OK;
}

static void lvv_sound_close(void)
{
    const int pins[3] = { lvv_p.setup.bclk, lvv_p.setup.lrclk, lvv_p.setup.din };
    i2s_channel_disable(lvv_i2s);
    i2s_del_channel(lvv_i2s);
    for (int i = 0; i < 3; i++) {
        uint32_t signal = lvv_pin_was[i] & GPIO_FUNC0_OUT_SEL_V;
        if (signal != SIG_GPIO_OUT_IDX) esp_rom_gpio_connect_out_signal((uint32_t)pins[i], signal, lvv_pin_was[i] & GPIO_FUNC0_OUT_INV_SEL, false);
    }
}
#endif

static void lvv_sound_task(void *unused)
{
    (void)unused;
    static int16_t out[LVV_CHUNK * 2];
    for (;;) {
        if (lvv_p.sound_wanted && !lvv_p.sound_open && !lvv_p.sound_failed) {
            /* LCD Wizard's music player has the same sound chip. Let it finish first, so it cannot take our pins away. */
            if (audio_is_playing && audio_stop && audio_is_playing()) {
                audio_stop();
                for (int i = 0; i < 200 && audio_is_playing(); i++) vTaskDelay(pdMS_TO_TICKS(10) + 1);
            }
            if (lvv_sound_open(lvv_p.f->rate)) lvv_p.sound_open = true;
            else lvv_p.sound_failed = true;
        } else if (!lvv_p.sound_wanted && lvv_p.sound_open) {
            lvv_sound_close();
            lvv_p.sound_open = false;
        }
        uint32_t n = 0;
        if (lvv_p.sound_open && lvv_p.playing && !lvv_p.paused) {
            int32_t v = lvv_p.volume * lvv_p.volume * 256 / 10000; /* ears hear steps this way as even */
            xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
            n = lvv_p.pushed - lvv_p.taken;
            if (n > LVV_CHUNK) n = LVV_CHUNK;
            for (uint32_t i = 0; i < n; i++) {
                const int16_t *s = &lvv_p.pcm[(lvv_p.taken + i) % LVV_PCM * 2];
                out[i * 2] = (int16_t)(s[0] * v >> 8);
                out[i * 2 + 1] = (int16_t)(s[1] * v >> 8);
            }
            lvv_p.taken = lvv_p.taken + n;
            xSemaphoreGive(lvv_p.lock);
        }
        if (n && !lvv_sound_write(out, n)) { /* a sound chip that has stopped must not stop the picture */
            lvv_sound_close();
            lvv_p.sound_failed = true;
            lvv_p.sound_open = false;
        }
        if (!n) vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
}

/* Adds sound, or silence when `from` is NULL. False when there is no room yet. */
static bool lvv_push(const int16_t *from, uint32_t n)
{
    if (LVV_PCM - (lvv_p.pushed - lvv_p.taken) < n) return false;
    for (uint32_t i = 0; i < n; i++) {
        int16_t *s = &lvv_p.pcm[(lvv_p.pushed + i) % LVV_PCM * 2];
        s[0] = from ? from[i * 2] : 0;
        s[1] = from ? from[i * 2 + 1] : 0;
    }
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    lvv_p.pushed = lvv_p.pushed + n;
    xSemaphoreGive(lvv_p.lock);
    return true;
}

/* ---- Playing ---- */

static uint32_t lvv_sound_end(void) { return lvv_p.base_ms + (uint32_t)((uint64_t)lvv_p.pushed * 1000 / lvv_p.f->rate); }

/* Makes sure there is sound up to `ms`, so the clock always gets there. */
static void lvv_cover(uint32_t ms)
{
    while (lvv_p.sound_open && lvv_sound_end() < ms && lvv_push(NULL, LVV_CHUNK)) {}
}

static const uint8_t *lvv_next(void)
{
    if (lvv_p.used && lvv_word(lvv_p.ring + lvv_p.r_at) == 0) { /* the rest of the ring was too short for a record */
        __atomic_sub_fetch(&lvv_p.used, lvv_p.ring_size - lvv_p.r_at, __ATOMIC_ACQ_REL);
        lvv_p.r_at = 0;
    }
    return lvv_p.used ? lvv_p.ring + lvv_p.r_at : NULL;
}

static void lvv_done_with(const uint8_t *r)
{
    uint32_t n = (8 + (lvv_word(r) >> 8) + 3) & ~3u;
    lvv_p.r_at = lvv_p.r_at + n == lvv_p.ring_size ? 0 : lvv_p.r_at + n;
    __atomic_sub_fetch(&lvv_p.used, n, __ATOMIC_ACQ_REL);
}

static void lvv_changed(void *user, int row, int x1, int x2)
{
    (void)user;
    if (x1 < lvv_p.x1[row]) lvv_p.x1[row] = (uint16_t)x1;
    if (x2 >= lvv_p.x2[row]) lvv_p.x2[row] = (uint16_t)(x2 + 1);
}

static void lvv_play_film(void)
{
    lvv_t *f = lvv_p.f;
    uint32_t frame_ms = f->frame_us / 1000, hidden = 0;
    int64_t then = esp_timer_get_time(), silent_us = 0;
    bool begun = false, skipping = true, live = f->live, drawn = false;
    lvv_p.waiting = true;
    while (!lvv_p.quit) {
        int64_t t = esp_timer_get_time();
        if (begun && !lvv_p.paused && !lvv_p.waiting) silent_us += t - then;
        then = t;
        if (lvv_p.lost) lvv_p.lost = false, skipping = true;
        if (lvv_p.again && drawn && !lvv_p.picture) {
            lvv_p.again = false;
            for (int i = 0; i < f->h / 16; i++) lvv_p.x1[i] = 0, lvv_p.x2[i] = f->w;
            __atomic_store_n(&lvv_p.picture, 1, __ATOMIC_RELEASE);
        }
        const uint8_t *r = lvv_next();
        if (lvv_p.paused && begun && !live) { vTaskDelay(pdMS_TO_TICKS(20) + 1); continue; }
        if (!r) {
            if (!live) lvv_p.waiting = true;
            vTaskDelay(pdMS_TO_TICKS(5) + 1);
            continue;
        }
        uint8_t kind = r[0];
        uint32_t size = lvv_word(r) >> 8, at = lvv_word(r + 4);
        if (lvv_p.waiting) {
            bool ready = live || lvv_p.complete || lvv_p.received_ms >= at + LVV_READY_MS || lvv_p.used > lvv_p.ring_size / 5 * 3;
            if (!ready) { vTaskDelay(pdMS_TO_TICKS(10) + 1); continue; }
            lvv_p.waiting = false;
        }
        if (!begun) {
            begun = true;
            silent_us = 0;
            lvv_p.base_ms = at;
        }
        uint32_t heard = lvv_p.taken > LVV_LAG ? lvv_p.taken - LVV_LAG : 0;
        uint32_t now = lvv_p.base_ms + (lvv_p.sound_open ? (uint32_t)((uint64_t)heard * 1000 / f->rate) : (uint32_t)(silent_us / 1000));
        lvv_p.now_ms = live ? at : now;

        if (kind == LVV_SOUND) {
            if (lvv_p.sound_open) {
                lvv_cover(at > 40 ? at - 40 : 0);
                if (LVV_PCM - (lvv_p.pushed - lvv_p.taken) < 1024) { vTaskDelay(pdMS_TO_TICKS(5) + 1); continue; }
                lvv_push(lvv_p.spare, (uint32_t)lvv_sound(r + 8, size, lvv_p.spare, 1024, 256));
            }
            lvv_done_with(r);
            continue;
        }
        if (!live && now < at) {
            lvv_cover(at + 100);
            vTaskDelay(pdMS_TO_TICKS(at - now < 10 ? at - now : 10) + 1);
            continue;
        }
        if (kind == LVV_END) {
            lvv_done_with(r);
            lvv_p.ended = true;
            break;
        }
        uint32_t behind = live ? 0 : now - at;
        if (behind > 1000 && !skipping) skipping = true;
        if (live && lvv_p.paused) skipping = true;
        if (skipping && (kind != LVV_FULL || lvv_p.paused)) { lvv_done_with(r); continue; }

        /* Give LVGL a moment to take the last picture. If it is too busy, this one is drawn over it. */
        for (int i = 0; i < 25 && lvv_p.picture == 1 && behind < frame_ms; i++) vTaskDelay(1);
        if (!lvv_swap(&lvv_p.picture, 1, 0)) while (lvv_p.picture == 2) vTaskDelay(1);
        int64_t begun_at = esp_timer_get_time();
        skipping = !lvv_picture(f, r + 8, size, kind == LVV_FULL, lvv_changed, NULL);
        lvv_p.unpack_us += (uint32_t)(esp_timer_get_time() - begun_at);
        lvv_done_with(r);
        if (skipping || (behind > frame_ms * 3 / 2 && ++hidden < 4)) {
            lvv_p.late = lvv_p.late + 1;
        } else {
            hidden = 0;
            drawn = true;
            __atomic_store_n(&lvv_p.picture, 1, __ATOMIC_RELEASE);
        }
        vTaskDelay(1); /* other tasks on this core need a turn, however busy the film is */
    }
}

static void lvv_play_task(void *unused)
{
    (void)unused;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        lvv_play_film();
        lvv_p.playing = false;
    }
}

/* ---- SD card ---- */

/* Everything that touches the card goes between these two. False when there is no card to touch. */
static bool lvv_card_take(void)
{
    lvv_p.card_busy = true;
    if (lvv_p.card_out || (card_present && !card_present())) {
        lvv_p.card_busy = false;
        return false;
    }
    if (panel_bus_take) panel_bus_take();
    return true;
}

static void lvv_card_give(void)
{
    if (panel_bus_give) panel_bus_give();
    lvv_p.card_busy = false;
}

static void lvv_card_close(void)
{
    if (lvv_p.file < 0) return;
    if (panel_bus_take) panel_bus_take(); /* even when the card has gone: this only lets go of it */
    close(lvv_p.file);
    if (panel_bus_give) panel_bus_give();
    lvv_p.file = -1;
}

/* Reads at a place in the open film, or on from the last one when `at` is -1. */
static int lvv_card_read(int32_t at, void *into, size_t n)
{
    if (lvv_p.file < 0 || !lvv_card_take()) return -1;
    int got = at >= 0 && lseek(lvv_p.file, (off_t)at, SEEK_SET) < 0 ? -1 : (int)read(lvv_p.file, into, n);
    lvv_card_give();
    return got;
}

static void lvv_card_path(char *out, size_t most, const char *file)
{
    snprintf(out, most, "%s/films/%s", lvv_p.card_root, file);
}

static bool lvv_card_open(void)
{
    char path[112];
    lvv_card_path(path, sizeof(path), lvv_p.card->file);
    if (!lvv_card_take()) return false;
    lvv_p.file = open(path, O_RDONLY);
    lvv_card_give();
    return lvv_p.file >= 0;
}

/* Goes to the last full picture before `ms`, using the list at the end of the film. */
static bool lvv_card_go(uint32_t ms)
{
    const uint8_t *h = lvv_p.head;
    uint32_t list = lvv_word(h + 28), from = lvv_p.head_size;
    uint8_t e[12];
    if (lvv_word(h + 32) || list > LVV_CARD_MOST || lvv_card_read((int32_t)list, e, 8) != 8 || memcmp(e, "IDX1", 4) != 0) return false;
    for (uint32_t low = 0, high = lvv_word(e + 4); low < high;) {
        uint32_t mid = low + (high - low) / 2;
        if (mid > 0xffffffu || lvv_card_read((int32_t)(list + 8 + mid * 12), e, 12) != 12) return false;
        if (lvv_word(e) <= ms) {
            from = lvv_word(e + 4);
            low = mid + 1;
        } else high = mid;
    }
    if (from < lvv_p.head_size || from >= list || !lvv_card_take()) return false;
    bool ok = lseek(lvv_p.file, (off_t)from, SEEK_SET) >= 0;
    lvv_card_give();
    return ok;
}

/* Finds the films on the card, and where each was left. */
static void lvv_card_look(void)
{
    static const char *const roots[] = { "/sd", "/sdcard" };
    char path[112];
    DIR *d = NULL;
    lvv_p.card_count = 0;
    for (int i = 0; i < 2 && !d; i++) {
        lvv_p.card_root = roots[i];
        lvv_card_path(path, sizeof(path), "");
        path[strlen(path) - 1] = 0;
        if (!lvv_card_take()) return;
        d = opendir(path);
        lvv_p.card_listing = d != NULL; /* LCD Wizard has to wait for this one too */
        lvv_card_give();
    }
    if (!d) return;
    while (lvv_p.card_count < LVV_FILMS) {
        lvv_card_t *c = &lvv_p.cards[lvv_p.card_count];
        if (!lvv_card_take()) break;
        struct dirent *e = readdir(d);
        size_t n = e ? strlen(e->d_name) : 0;
        bool film = n > 4 && n < sizeof(c->file) && e->d_name[0] != '.' && strcasecmp(e->d_name + n - 4, ".lvv") == 0;
        if (film) memcpy(c->file, e->d_name, n + 1);
        lvv_card_give();
        if (!e) break;
        if (!film) continue;
        uint8_t h[40];
        lvv_card_path(path, sizeof(path), c->file);
        if (!lvv_card_take()) break;
        int f = open(path, O_RDONLY);
        bool ok = f >= 0 && read(f, h, sizeof(h)) == (ssize_t)sizeof(h) && lvv_head_size(h) != 0;
        if (f >= 0) close(f);
        lvv_card_give();
        if (!ok) continue;
        uint32_t mark = 2166136261u; /* a short name for the file that stays the same */
        for (const char *p = c->file; *p; p++) mark = (mark ^ (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 16777619u; /* cards ignore capitals */
        snprintf(c->id, sizeof(c->id), "sd%08lx", (unsigned long)mark);
        c->w = (uint16_t)(h[8] | h[9] << 8);
        c->h = (uint16_t)(h[10] | h[11] << 8);
        c->length_ms = lvv_word(h + 20);
        c->at_ms = 0;
        lvv_p.card_count++;
    }
    if (panel_bus_take) panel_bus_take();
    closedir(d);
    if (panel_bus_give) panel_bus_give();
    lvv_p.card_listing = false;

    lvv_card_path(path, sizeof(path), "places.txt");
    if (!lvv_card_take()) return;
    FILE *f = fopen(path, "r");
    char line[48], id[16];
    unsigned long at;
    while (f && fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%15s %lu", id, &at) != 2) continue;
        for (uint32_t i = 0; i < lvv_p.card_count; i++)
            if (strcmp(lvv_p.cards[i].id, id) == 0 && at < lvv_p.cards[i].length_ms) lvv_p.cards[i].at_ms = (uint32_t)at;
    }
    if (f) fclose(f);
    lvv_card_give();
}

/* Remembers where a film from the card was left. */
static void lvv_keep_place(void)
{
    if (!lvv_p.active || !lvv_p.card || !lvv_p.head_size) return;
    uint32_t at = lvv_p.now_ms;
    if (lvv_p.ended || at < 10000 || at + 15000 > lvv_p.length_ms) at = 0;
    if (at == lvv_p.card->at_ms) return;
    lvv_p.card->at_ms = at;
    char path[112];
    lvv_card_path(path, sizeof(path), "places.txt");
    if (!lvv_card_take()) return;
    FILE *f = fopen(path, "w");
    for (uint32_t i = 0; f && i < lvv_p.card_count; i++)
        if (lvv_p.cards[i].at_ms) fprintf(f, "%s %lu\n", lvv_p.cards[i].id, (unsigned long)lvv_p.cards[i].at_ms);
    if (f) fclose(f);
    lvv_card_give();
}

/* ---- Network ---- */

static void lvv_hang_up(void)
{
    lvv_card_close();
    if (lvv_p.sock >= 0) close(lvv_p.sock);
    lvv_p.sock = -1;
    lvv_p.claim = 0;
}

static void lvv_expect(int stage, uint8_t *into, uint32_t need)
{
    lvv_p.stage = stage;
    lvv_p.into = into;
    lvv_p.need = need;
    lvv_p.got = 0;
}

static bool lvv_online(esp_netif_ip_info_t *ip)
{
    esp_netif_t *n = esp_netif_get_default_netif();
    return n && esp_netif_is_netif_up(n) && esp_netif_get_ip_info(n, ip) == ESP_OK && ip->ip.addr != 0;
}

/* Shouts on the network, and waits half a second for the encoder to answer. */
static bool lvv_find(const esp_netif_ip_info_t *ip)
{
    if (lvv_p.setup.computer[0]) return inet_aton(lvv_p.setup.computer, &lvv_p.computer) != 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return false;
    int yes = 1;
    struct timeval wait = { 0, 500000 };
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    struct sockaddr_in to, from;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(lvv_p.setup.port);
    const char hello[] = "ESP32_Media_Encoder?";
    /* Some routers pass only one of these two on. */
    to.sin_addr.s_addr = ip->ip.addr | ~ip->netmask.addr;
    sendto(s, hello, sizeof(hello) - 1, 0, (struct sockaddr *)&to, sizeof(to));
    to.sin_addr.s_addr = 0xffffffffu;
    sendto(s, hello, sizeof(hello) - 1, 0, (struct sockaddr *)&to, sizeof(to));
    char answer[32];
    socklen_t n = sizeof(from);
    bool ok = recvfrom(s, answer, sizeof(answer), 0, (struct sockaddr *)&from, &n) == 20 && memcmp(answer, "ESP32_Media_Encoder!", 20) == 0;
    if (ok) lvv_p.computer = from.sin_addr;
    close(s);
    return ok;
}

/* Connects and sends a request. Returns the socket, or -1. */
static int lvv_dial(const char *request)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(lvv_p.setup.port);
    to.sin_addr = lvv_p.computer;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    int bad = connect(s, (struct sockaddr *)&to, sizeof(to));
    if (bad && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval wait = { 2, 0 };
        socklen_t n = sizeof(bad);
        if (select(s + 1, NULL, &w, NULL, &wait) != 1 || getsockopt(s, SOL_SOCKET, SO_ERROR, &bad, &n)) bad = 1;
    }
    size_t n = strlen(request);
    if (bad || send(s, request, n, 0) != (ssize_t)n) {
        close(s);
        return -1;
    }
    return s;
}

/* A short question to the encoder. Returns the length of the answer, or -1 for no answer and -2 for a refusal. */
static int lvv_ask(const char *request, char *out, size_t most)
{
    int s = lvv_dial(request);
    if (s < 0) return -1;
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) & ~O_NONBLOCK);
    struct timeval wait = { 3, 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    size_t n = 0;
    ssize_t k;
    while (n < most - 1 && (k = recv(s, out + n, most - 1 - n, 0)) > 0) n += (size_t)k;
    close(s);
    out[n] = 0;
    char *text = strstr(out, "\r\n\r\n");
    if (!text) return -1;
    if (strncmp(out + 8, " 200", 4) != 0) return -2;
    n -= (size_t)(text + 4 - out);
    memmove(out, text + 4, n + 1);
    return (int)n;
}

static void lvv_free_film(void)
{
    free(lvv_p.ring);
    free(lvv_p.pcm);
    free(lvv_p.spare);
    if (lvv_p.f) {
        free(lvv_p.f->pixels);
        free(lvv_p.f->before);
    }
    free(lvv_p.f);
    lvv_p.ring = NULL;
    lvv_p.pcm = lvv_p.spare = NULL;
    lvv_p.f = NULL;
}

static void lvv_end_film(void)
{
    lvv_hang_up();
    lvv_p.quit = true;
    lvv_p.sound_wanted = false;
    while (lvv_p.playing || lvv_p.sound_open) vTaskDelay(1);
    if (!lvv_swap(&lvv_p.picture, 1, 0)) while (lvv_p.picture == 2) vTaskDelay(1);
    lvv_free_film();
    lvv_p.quit = false;
    lvv_p.no_room = false;
    lvv_p.ended = false;
    lvv_p.waiting = false;
    lvv_p.paused = false;
    lvv_p.active = false;
    lvv_p.film[0] = 0;
    lvv_p.card = NULL;
}

static void lvv_problem(int what)
{
    lvv_p.status = what;
    lvv_p.problem_at = esp_timer_get_time();
}

static void lvv_begin_film(const char *id, uint32_t ms)
{
    lvv_end_film();
    lvv_p.f = (lvv_t *)heap_caps_malloc_prefer(sizeof(lvv_t), 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!lvv_p.f) {
        lvv_problem(LVV_NO_MEMORY);
        return;
    }
    memset(lvv_p.f, 0, sizeof(lvv_t)); /* it may be freed again before the film has opened */
    strncpy(lvv_p.film, id, sizeof(lvv_p.film) - 1);
    for (uint32_t i = 0; i < lvv_p.card_count; i++) if (strcmp(lvv_p.cards[i].id, id) == 0) lvv_p.card = &lvv_p.cards[i];
    lvv_p.start_ms = ms;
    lvv_p.now_ms = ms;
    lvv_p.r_at = lvv_p.w_at = lvv_p.head_size = lvv_p.last_kind = 0;
    lvv_p.used = 0;
    lvv_p.late = 0;
    lvv_p.received_ms = 0;
    lvv_p.length_ms = 0;
    lvv_p.complete = false;
    lvv_p.lost = false;
    lvv_p.fails = 0;
    lvv_p.retry_at = 0;
    lvv_p.status = LVV_READY;
    lvv_p.active = true;
}

/* The header is here: get the memory this film needs, and start the player. */
static bool lvv_got_head(void)
{
    if (lvv_p.head_size) return true; /* carrying on after a break */
    lvv_t *f = lvv_p.f;
    if (!lvv_open(f, lvv_p.head, lvv_p.need)) return false;
    lvv_p.head_size = lvv_p.need;
    lvv_p.length_ms = f->length_ms;
    f->pixels = (uint16_t *)lvv_big((size_t)f->w * f->h * 2);
    f->before = (uint16_t *)heap_caps_malloc_prefer((size_t)f->w * (LVV_BLOCK + LVV_REACH) * 2, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (f->rate) {
        lvv_p.pcm = (int16_t *)lvv_big(LVV_PCM * 4);
        lvv_p.spare = (int16_t *)lvv_big(1024 * 4);
    }
    /* As much as the board can spare, up to a megabyte: about ten seconds of film. LVGL's copy of the picture comes later and has to fit too. */
    size_t room = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), others = (size_t)lvv_p.panel_w * lvv_p.panel_h * 2 + 240 * 1024;
    lvv_p.ring_size = room > others + (1u << 20) ? 1u << 20 : room > others + 262144 ? (uint32_t)(room - others) & ~4095u : 262144;
    lvv_p.ring = (uint8_t *)lvv_big(lvv_p.ring_size);
    if (!lvv_p.ring || !f->pixels || !f->before || (f->rate && (!lvv_p.pcm || !lvv_p.spare))) {
        lvv_p.status = LVV_NO_MEMORY;
        return false;
    }
    memset(f->pixels, 0, (size_t)f->w * f->h * 2);
    memset(lvv_p.x1, 0xff, sizeof(lvv_p.x1));
    memset(lvv_p.x2, 0, sizeof(lvv_p.x2));
    lvv_p.pushed = 0;
    lvv_p.taken = 0;
    lvv_p.sound_failed = false;
    lvv_p.sound_wanted = f->rate != 0;
    while (lvv_p.sound_wanted && !lvv_p.sound_open && !lvv_p.sound_failed) vTaskDelay(1);
    lvv_p.playing = true;
    xTaskNotifyGive(lvv_p.play);
    return true;
}

/* Finds room in the ring for the record whose first 8 bytes are in head. 1 yes, 0 not yet, -1 it is nonsense. */
static int lvv_make_room(void)
{
    uint32_t kind = lvv_p.head[0], size = lvv_word(lvv_p.head) >> 8, n = (8 + size + 3) & ~3u;
    if ((kind != LVV_FULL && kind != LVV_CHANGES && kind != LVV_SOUND && kind != LVV_END) || size > LVV_RECORD_MOST || n > lvv_p.ring_size / 2) return -1;
    uint32_t tail = lvv_p.ring_size - lvv_p.w_at, pad = tail < n ? tail : 0;
    if (lvv_p.ring_size - lvv_p.used < pad + n) return 0;
    if (pad) {
        memset(lvv_p.ring + lvv_p.w_at, 0, 4);
        lvv_p.w_at = 0;
        __atomic_add_fetch(&lvv_p.used, pad, __ATOMIC_ACQ_REL);
    }
    lvv_p.claim = n;
    memcpy(lvv_p.ring + lvv_p.w_at, lvv_p.head, 8);
    lvv_expect(LVV_DATA, lvv_p.ring + lvv_p.w_at + 8, size);
    return 1;
}

static void lvv_keep_record(void)
{
    uint32_t kind = lvv_p.head[0], at = lvv_word(lvv_p.head + 4);
    lvv_expect(LVV_RECORD, lvv_p.head, 8);
    if (lvv_p.catching_up) { /* already have it, up to the last one that arrived whole */
        if (kind == lvv_p.last_kind && at == lvv_p.last_at) lvv_p.catching_up = false;
        else if (at > lvv_p.last_at + 2000) {
            lvv_p.catching_up = false;
            lvv_p.lost = true;
        }
        lvv_p.claim = 0;
        return;
    }
    lvv_p.last_kind = kind;
    lvv_p.last_at = at;
    if (kind != LVV_SOUND) lvv_p.received_ms = at;
    if (kind == LVV_END) lvv_p.complete = true;
    lvv_p.w_at = lvv_p.w_at + lvv_p.claim == lvv_p.ring_size ? 0 : lvv_p.w_at + lvv_p.claim;
    __atomic_add_fetch(&lvv_p.used, lvv_p.claim, __ATOMIC_ACQ_REL);
    lvv_p.claim = 0;
}

/* The bytes that were expected have arrived. False if the stream makes no sense. */
static bool lvv_arrived(void)
{
    switch (lvv_p.stage) {
    case LVV_HTTP: { /* the reply header, one byte at a time until its empty line */
        uint32_t n = lvv_p.got;
        if (n >= 4 && memcmp(lvv_p.head + n - 4, "\r\n\r\n", 4) == 0) {
            if (strncmp((char *)lvv_p.head + 8, " 200", 4) != 0) {
                if (strncmp((char *)lvv_p.head + 8, " 404", 4) == 0) lvv_p.status = LVV_NO_FILM;
                return false;
            }
            lvv_expect(LVV_HEAD, lvv_p.head, 8);
            return true;
        }
        lvv_p.need++;
        return n < 512;
    }
    case LVV_HEAD: {
        uint32_t n = (uint32_t)lvv_head_size(lvv_p.head);
        if (!n) return false;
        lvv_p.stage = LVV_HEAD_REST;
        lvv_p.need = n;
        return true;
    }
    case LVV_HEAD_REST:
        if (!lvv_got_head() || (lvv_p.card && !lvv_card_go(lvv_p.start_ms))) return false;
        lvv_expect(LVV_RECORD, lvv_p.head, 8);
        return true;
    case LVV_RECORD:
        return lvv_make_room() >= 0;
    default:
        lvv_keep_record();
        return true;
    }
}

/* Takes what has arrived. False when the connection is no use any more. */
static bool lvv_pull(void)
{
    for (int turns = 0; turns < 64 && !lvv_p.complete; turns++) {
        while (lvv_p.got == lvv_p.need) {
            int stage = lvv_p.stage;
            if (!lvv_arrived()) return false;
            if (stage == LVV_RECORD && lvv_p.stage == LVV_RECORD) { /* the ring is full, which is good */
                lvv_p.heard_from = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(20) + 1);
                return true;
            }
            if (lvv_p.complete) return true;
        }
        if (lvv_p.card) {
            /* Small bites, so the screen gets its turn on the wires in between. */
            uint32_t left = lvv_p.need - lvv_p.got;
            int k = lvv_card_read(-1, lvv_p.into + lvv_p.got, left < 8192 ? left : 8192);
            if (k <= 0) return false;
            lvv_p.got += (uint32_t)k;
            /* Flat out until there is enough to start, then gently, so unpacking gets most of the time. */
            if (lvv_p.received_ms > lvv_p.start_ms + LVV_READY_MS) vTaskDelay(pdMS_TO_TICKS(k > 2048 ? 12 : 1) + 1);
            else if (k > 2048) vTaskDelay(1);
            continue;
        }
        ssize_t n = recv(lvv_p.sock, lvv_p.into + lvv_p.got, lvv_p.need - lvv_p.got, MSG_DONTWAIT);
        if (n > 0) {
            lvv_p.got += (uint32_t)n;
            lvv_p.heard_from = esp_timer_get_time();
        } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            return false;
        } else {
            if (esp_timer_get_time() - lvv_p.heard_from > 8000000) return false; /* the Wi-Fi dropped without a word */
            fd_set r;
            FD_ZERO(&r);
            FD_SET(lvv_p.sock, &r);
            struct timeval wait = { 0, 20000 };
            select(lvv_p.sock + 1, &r, NULL, NULL, &wait);
            return true;
        }
    }
    vTaskDelay(1);
    return true;
}

static void lvv_fetch(void)
{
    int64_t t = esp_timer_get_time();
    if (lvv_p.card) {
        if (lvv_p.file < 0) lvv_expect(LVV_HEAD, lvv_p.head, 8);
        if (!lvv_p.card_out && (lvv_p.file >= 0 || lvv_card_open()) && lvv_pull()) return;
        int why = lvv_p.status == LVV_NO_MEMORY ? LVV_NO_MEMORY : lvv_p.card_out || (card_present && !card_present()) ? LVV_CARD_GONE : LVV_BAD_FILM;
        lvv_end_film();
        lvv_problem(why);
        return;
    }
    if (lvv_p.sock < 0) {
        if (t < lvv_p.retry_at) { vTaskDelay(pdMS_TO_TICKS(20) + 1); return; }
        /* After a break, go back a little: the stream restarts at a full picture, and what is already here is skipped. */
        bool again = lvv_p.last_kind != 0 && !lvv_p.f->live;
        uint32_t ms = !again ? lvv_p.start_ms : lvv_p.last_at > 600 ? lvv_p.last_at - 600 : 0;
        char q[160];
        snprintf(q, sizeof(q), "GET /stream/%s?code=%s&ms=%lu HTTP/1.0\r\n\r\n", lvv_p.film, lvv_p.setup.code, (unsigned long)ms);
        lvv_p.catching_up = again;
        lvv_p.sock = lvv_dial(q);
        lvv_p.heard_from = t;
        lvv_expect(LVV_HTTP, lvv_p.head, 1);
    }
    uint32_t before = lvv_p.last_at;
    if (lvv_p.sock >= 0 && lvv_pull()) {
        if (lvv_p.last_at != before) lvv_p.fails = 0;
        return;
    }
    lvv_hang_up();
    lvv_p.retry_at = esp_timer_get_time() + 1000000;
    if (lvv_p.status == LVV_NO_FILM || lvv_p.status == LVV_NO_MEMORY || (++lvv_p.fails > 5 && !lvv_p.head_size)) {
        int why = lvv_p.status == LVV_READY ? LVV_NO_FILM : lvv_p.status;
        lvv_end_film();
        lvv_problem(why);
    }
}

static void lvv_obey(const lvv_order_t *o)
{
    int32_t v = o->n;
    switch (o->what) {
    case 'p': lvv_keep_place(); lvv_begin_film(o->id, (uint32_t)v); break;
    case 'k': /* to a place, or by an amount when id is set */
        if (!lvv_p.active || (lvv_p.f && lvv_p.f->live)) break;
        if (o->id[0]) v += (int32_t)lvv_p.now_ms;
        if (v < 0) v = 0;
        if (lvv_p.head_size && (uint32_t)v + 1000 > lvv_p.f->length_ms) v = lvv_p.f->length_ms > 1000 ? (int32_t)lvv_p.f->length_ms - 1000 : 0;
        char id[16];
        memcpy(id, lvv_p.film, sizeof(id));
        lvv_begin_film(id, (uint32_t)v);
        break;
    case 'z':
        lvv_p.paused = v != 0;
        if (v) lvv_keep_place();
        break;
    case 'v': lvv_p.volume = v < 0 ? 0 : v > 100 ? 100 : v; break;
    case 's': lvv_keep_place(); lvv_end_film(); break;
    }
}

/* Orders from the Library page come back as words. */
static void lvv_obey_words(const char *w)
{
    lvv_order_t o;
    memset(&o, 0, sizeof(o));
    unsigned long n = 0;
    if (sscanf(w, "play %15s %lu", o.id, &n) == 2) o.what = 'p';
    else if (sscanf(w, "seek %lu", &n) == 1) o.what = 'k';
    else if (sscanf(w, "volume %lu", &n) == 1) o.what = 'v';
    else if (strcmp(w, "pause") == 0) o.what = 'z', n = 1;
    else if (strcmp(w, "resume") == 0) o.what = 'z';
    else if (strcmp(w, "stop") == 0) o.what = 's';
    else return;
    o.n = (int32_t)n;
    lvv_obey(&o);
}

static void lvv_tell(char *text, size_t most)
{
    const char *state = !lvv_p.active ? "ready" : lvv_p.ended ? "ended" : lvv_p.paused ? "paused" : lvv_p.waiting || !lvv_p.playing ? "loading" : "playing";
    uint32_t now = lvv_p.now_ms, ahead = lvv_p.active && lvv_p.received_ms > now ? lvv_p.received_ms - now : 0;
    char q[256];
    snprintf(q, sizeof(q), "GET /board?code=%s&id=%s&film=%s&state=%s&ms=%lu&ahead=%lu&late=%lu&volume=%ld HTTP/1.0\r\n\r\n", lvv_p.setup.code, lvv_p.id, lvv_p.film,
             state, (unsigned long)now, (unsigned long)ahead, (unsigned long)lvv_p.late, (long)lvv_p.volume);
    int n = lvv_ask(q, text, most);
    if (n == -2) {
        lvv_p.status = LVV_BAD_CODE;
        lvv_p.found = false;
    } else if (n < 0) {
        if (!lvv_p.active || lvv_p.card) lvv_p.found = false; /* it may have a new address, and waiting for it would hold up a film from the card */
    } else {
        if (lvv_p.status == LVV_LOOKING || lvv_p.status == LVV_BAD_CODE || lvv_p.status == LVV_NO_WIFI) lvv_p.status = LVV_READY;
        lvv_obey_words(text);
    }
}

/* Makes the list on the panel: films on the card first, then what the computer said, if it was asked. */
static void lvv_make_list(char *text)
{
    uint32_t n = 0;
    memset(lvv_p.incoming, 0, sizeof(lvv_film_t) * LVV_FILMS);
    for (uint32_t i = 0; i < lvv_p.card_count; i++) {
        const lvv_card_t *c = &lvv_p.cards[i];
        if (c->w > lvv_p.panel_w || c->h > lvv_p.panel_h) continue;
        lvv_film_t *f = &lvv_p.incoming[n++];
        memcpy(f->id, c->id, sizeof(f->id));
        snprintf(f->name, sizeof(f->name), "SD: %.*s", (int)strlen(c->file) - 4, c->file);
        f->length_ms = c->length_ms;
        f->at_ms = c->at_ms;
    }
    for (char *l = text, *end; l && n < LVV_FILMS && (end = strchr(l, '\n')) != NULL; l = end + 1) {
        *end = 0;
        lvv_film_t *f = &lvv_p.incoming[n];
        unsigned long len = 0, at = 0;
        if (sscanf(l, "%15[^\t]\t%lu\t%lu\t%63[^\n]", f->id, &len, &at, f->name) < 3) continue;
        f->length_ms = (uint32_t)len;
        f->at_ms = (uint32_t)at;
        n++;
    }
    if (n == lvv_p.film_count && (n || lvv_p.films_version || !text) && memcmp(lvv_p.films, lvv_p.incoming, sizeof(lvv_film_t) * LVV_FILMS) == 0) return;
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    memcpy(lvv_p.films, lvv_p.incoming, sizeof(lvv_film_t) * LVV_FILMS);
    lvv_p.film_count = n;
    lvv_p.films_version = lvv_p.films_version + 1;
    xSemaphoreGive(lvv_p.lock);
}

static void lvv_fetch_list(char *text, size_t most)
{
    char q[128];
    snprintf(q, sizeof(q), "GET /films?code=%s&w=%u&h=%u HTTP/1.0\r\n\r\n", lvv_p.setup.code, lvv_p.panel_w, lvv_p.panel_h);
    if (lvv_ask(q, text, most) >= 0) lvv_make_list(text);
}

/* Between films: looks at the card when it is put in, and now and then in case films were added to it. */
static void lvv_watch_card(void)
{
    int64_t t = esp_timer_get_time();
    if (lvv_p.card_out && card_present && card_present() && !(card_going && card_going())) lvv_p.card_out = false;
    uint32_t here = card_present ? (card_present() ? 1 + (card_rev ? card_rev() : 0) : 0) : 1;
    if (here == lvv_p.card_seen && t - lvv_p.card_looked < 30000000) return;
    lvv_p.card_seen = here;
    lvv_p.card_looked = t;
    lvv_card_look();
    lvv_p.listed = 0; /* the computer's films are added again on the next turn */
    if (!lvv_p.found) lvv_make_list(NULL);
}

/* A wait that ends at once when somebody presses something. */
static void lvv_rest(uint32_t ms)
{
    lvv_order_t o;
    xQueuePeek(lvv_p.orders, &o, pdMS_TO_TICKS(ms));
}

static void lvv_net_task(void *unused)
{
    (void)unused;
    const size_t most = 5120;
    char *text = (char *)lvv_big(most);
    for (;;) {
        lvv_order_t o;
        while (xQueueReceive(lvv_p.orders, &o, 0) == pdTRUE) lvv_obey(&o);
        if (lvv_p.no_room) {
            lvv_end_film();
            lvv_problem(LVV_NO_MEMORY);
        }
        int64_t t = esp_timer_get_time();
        esp_netif_ip_info_t ip;
        bool online = lvv_online(&ip);
        if (lvv_p.status >= LVV_NO_MEMORY && !lvv_p.active && t - lvv_p.problem_at > 4000000) lvv_p.status = lvv_p.found ? LVV_READY : LVV_LOOKING;
        if (!lvv_p.active && lvv_p.panel_w) lvv_watch_card();
        if (lvv_p.card) {
            if (online && !lvv_p.found && t - lvv_p.asked > 5000000) {
                lvv_p.found = lvv_find(&ip); /* so the computer can pause it too */
                lvv_p.asked = lvv_p.found ? 0 : t;
            }
            if (online && lvv_p.found && (t - lvv_p.asked > 1000000 || lvv_p.ended)) {
                lvv_tell(text, most);
                lvv_p.asked = esp_timer_get_time();
                if (!lvv_p.card) continue; /* it was told to do something else */
            }
            if (lvv_p.ended) {
                lvv_keep_place();
                lvv_end_film();
                lvv_make_list(NULL);
                lvv_p.listed = 0;
            } else if (!lvv_p.complete) {
                lvv_fetch();
            } else {
                lvv_card_close();
                lvv_rest(30);
            }
        } else if (!online) {
            /* What has already arrived keeps playing. */
            lvv_hang_up();
            if (!lvv_p.active) {
                if (lvv_p.found) lvv_make_list(NULL);
                lvv_p.found = false;
                if (lvv_p.status < LVV_NO_MEMORY) lvv_p.status = LVV_NO_WIFI;
            }
            lvv_rest(100);
        } else if (!lvv_p.found) {
            if (lvv_p.status == LVV_NO_WIFI) lvv_p.status = LVV_LOOKING;
            lvv_p.found = lvv_find(&ip);
            lvv_p.asked = lvv_p.listed = 0;
            if (!lvv_p.found && !lvv_p.active && lvv_p.status != LVV_BAD_CODE && lvv_p.status < LVV_NO_MEMORY) {
                lvv_p.status = LVV_LOOKING;
                lvv_make_list(NULL);
            }
            if (!lvv_p.found || lvv_p.status == LVV_BAD_CODE) lvv_rest(1500);
            if (lvv_p.found) lvv_tell(text, most);
        } else {
            if (t - lvv_p.asked > 1000000 || lvv_p.ended) {
                lvv_p.asked = t;
                lvv_tell(text, most);
            }
            if (lvv_p.ended) lvv_end_film();
            if (!lvv_p.active && lvv_p.found && t - lvv_p.listed > 5000000) {
                lvv_p.listed = t;
                lvv_fetch_list(text, most);
            }
            if (lvv_p.active && !lvv_p.card && !lvv_p.complete) lvv_fetch();
            else if (!lvv_p.card) {
                lvv_hang_up();
                lvv_rest(30);
            }
        }
    }
}

/* ---- Buttons and the picture, on LVGL's own task ---- */

static void lvv_give(char what, const char *id, int32_t n)
{
    lvv_order_t o;
    memset(&o, 0, sizeof(o));
    o.what = what;
    o.n = n;
    if (id) strncpy(o.id, id, sizeof(o.id) - 1);
    if (lvv_p.orders) xQueueSend(lvv_p.orders, &o, 0);
}

void lvv_player_play(const char *id, uint32_t ms) { lvv_give('p', id, (int32_t)ms); }
void lvv_player_pause(bool pause) { lvv_give('z', NULL, pause); }
void lvv_player_skip(int seconds) { lvv_give('k', "by", seconds * 1000); }
void lvv_player_volume(int percent) { lvv_give('v', NULL, percent); }
void lvv_player_stop(void) { lvv_give('s', NULL, 0); }
void lvv_player_full(bool full)
{
    lvv_p.full = full;
    lvv_p.again = true;
}

static void lvv_text(lv_obj_t *label, const char *text)
{
#if LV_USE_LABEL
    if (label && strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
#else
    (void)label;
    (void)text;
#endif
}

static lv_obj_t *lvv_label(lv_obj_t *parent, const char *text)
{
#if LV_USE_LABEL
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    return l;
#else
    (void)parent;
    (void)text;
    return NULL;
#endif
}

static lv_obj_t *lvv_box(lv_obj_t *parent, int w, int h, uint32_t colour)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static void lvv_hide(lv_obj_t *o, bool hide)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == hide) return;
    if (hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void lvv_buttons(bool show)
{
    lvv_hide(lvv_p.top, !show);
    lvv_hide(lvv_p.middle, !show);
    lvv_hide(lvv_p.bar, !show);
}

/* What the buttons do */
enum { LVV_DO_SHOW, LVV_DO_FILMS, LVV_DO_BACK, LVV_DO_PAUSE, LVV_DO_ON, LVV_DO_QUIETER, LVV_DO_LOUDER, LVV_DO_FULL, LVV_DO_FILM = 100 };

static void lvv_touch(lv_event_t *e)
{
    intptr_t what = (intptr_t)lv_event_get_user_data(e);
    lvv_p.touched = lv_tick_get();
    if (what == LVV_DO_SHOW) lvv_buttons(lv_obj_has_flag(lvv_p.bar, LV_OBJ_FLAG_HIDDEN));
    else if (what == LVV_DO_FILMS) lvv_player_stop();
    else if (what == LVV_DO_BACK) lvv_player_skip(-10);
    else if (what == LVV_DO_PAUSE) lvv_player_pause(!lvv_p.paused);
    else if (what == LVV_DO_ON) lvv_player_skip(10);
    else if (what == LVV_DO_QUIETER) lvv_player_volume(lvv_p.volume - 10);
    else if (what == LVV_DO_LOUDER) lvv_player_volume(lvv_p.volume + 10);
    else if (what == LVV_DO_FULL) {
        lvv_player_full(!lvv_p.full);
        lv_obj_invalidate(lvv_p.full_button);
    } else if (what >= LVV_DO_FILM) {
        xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
        lvv_film_t f = lvv_p.films[what - LVV_DO_FILM];
        xSemaphoreGive(lvv_p.lock);
        lvv_player_play(f.id, f.at_ms);
    }
}

/* The line: touch it or drag along it, and the film goes there when the finger lets go. */
static void lvv_drag(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_RELEASED && code != LV_EVENT_PRESS_LOST) return; /* being drawn is an event too */
    lvv_p.touched = lv_tick_get();
    if (code == LV_EVENT_PRESS_LOST) lvv_p.held_ms = -1;
    if (!lvv_p.length_ms || !lv_indev_active()) return;
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_area_t a;
        lv_indev_get_point(lv_indev_active(), &p);
        lv_obj_get_coords(lvv_p.track, &a);
        int32_t wide = a.x2 - a.x1, at = p.x < a.x1 ? 0 : p.x > a.x2 ? wide : p.x - a.x1;
        lvv_p.held_ms = (int32_t)((uint64_t)lvv_p.length_ms * (uint32_t)at / (uint32_t)(wide + 1));
        lvv_p.held = 0;
    } else if (code == LV_EVENT_RELEASED && lvv_p.held_ms >= 0) {
        lvv_give('k', NULL, lvv_p.held_ms);
        lvv_p.held = lv_tick_get() | 1;
    }
}

/* The signs on the buttons are drawn here, because a project's own font may not have them. */
static void lvv_mark(lv_layer_t *layer, int x, int y, int w, int h)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_white();
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(layer, &d, &a);
}

static void lvv_sign(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords((lv_obj_t *)lv_event_get_target(e), &a);
    int x = (a.x1 + a.x2 + 1) / 2, y = (a.y1 + a.y2 + 1) / 2, r = (a.y2 - a.y1 + 1) / 4;
    intptr_t what = (intptr_t)lv_event_get_user_data(e);
    if (what == LVV_DO_PAUSE && lvv_p.paused) { /* a triangle */
        for (int i = -r; i < r; i++) lvv_mark(l, x - r * 2 / 3, y + i, 2 + (r - (i < 0 ? -i : i + 1)) * 7 / 4, 1);
    } else if (what == LVV_DO_PAUSE) {
        lvv_mark(l, x - r * 3 / 4, y - r, r / 2 + 1, r * 2);
        lvv_mark(l, x + r / 4, y - r, r / 2 + 1, r * 2);
    } else if (what == LVV_DO_FILMS) { /* an arrow to the left */
        for (int i = -r; i <= r; i++) lvv_mark(l, x - r / 2 + (i < 0 ? -i : i) - 1, y + i, 3, 1);
    } else if (what == LVV_DO_QUIETER || what == LVV_DO_LOUDER) {
        lvv_mark(l, x - r + 1, y - 1, r * 2 - 1, 3);
        if (what == LVV_DO_LOUDER) lvv_mark(l, x - 1, y - r + 1, 3, r * 2 - 1);
    } else if (what == LVV_DO_FULL) { /* four corners, pointing out, or in when it is full already */
        int far = r + 2, arm = r - 1;
        for (int i = 0; i < 4; i++) {
            int right = i & 1, low = i >> 1, cx = right ? x + far - 2 : x - far, cy = low ? y + far - 2 : y - far;
            if (lvv_p.full) cx += right ? 1 - arm : arm - 1, cy += low ? 1 - arm : arm - 1;
            bool to_right = right == (int)lvv_p.full, down = low == (int)lvv_p.full;
            lvv_mark(l, to_right ? cx : cx + 2 - arm, cy, arm, 2);
            lvv_mark(l, cx, down ? cy : cy + 2 - arm, 2, arm);
        }
    }
}

/* With `text` it is a word, without it a sign. Gives back the word, or the button when it has a sign. */
static lv_obj_t *lvv_button(lv_obj_t *parent, int x, int y, int w, int h, const char *text, intptr_t what)
{
    lv_obj_t *b = lvv_box(parent, w, h, 0x282c35);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_radius(b, what >= LVV_DO_FILM ? 6 : LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0xff8a1f), LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 4);
    lv_obj_add_event_cb(b, lvv_touch, LV_EVENT_CLICKED, (void *)what);
    if (!text) {
        lv_obj_add_event_cb(b, lvv_sign, LV_EVENT_DRAW_POST, (void *)what);
        return b;
    }
    lv_obj_t *l = lvv_label(b, text);
    if (l) lv_obj_center(l);
    return l;
}

/* Tells LVGL that nothing under the film can be seen, so it is not painted first. */
static void lvv_covers(lv_event_t *e)
{
    lv_area_t a;
    lv_obj_get_coords((lv_obj_t *)lv_event_get_target(e), &a);
    const lv_area_t *want = lv_event_get_cover_area(e);
    if (lvv_p.front && want->x1 >= a.x1 && want->y1 >= a.y1 && want->x2 <= a.x2 && want->y2 <= a.y2) lv_event_set_cover_res(e, LV_COVER_RES_COVER);
}

static void lvv_paint(lv_event_t *e)
{
    if (!lvv_p.front) return;
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    lv_draw_image_dsc_t d;
    lv_draw_image_dsc_init(&d);
    d.src = &lvv_p.image;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    a.x2 = a.x1 + (int32_t)lvv_p.image.header.w - 1;
    a.y2 = a.y1 + (int32_t)lvv_p.image.header.h - 1;
    lv_draw_image(lv_event_get_layer(e), &d, &a);
}

static void lvv_gone(lv_event_t *e)
{
    (void)e;
    lvv_p.root = NULL;
    lvv_p.shown_version = 0;
    lvv_player_stop();
}

static void lvv_build(lv_obj_t *panel)
{
    lv_obj_update_layout(panel);
    int w = lv_obj_get_content_width(panel), h = lv_obj_get_content_height(panel);
    if (w < 32 || h < 32) return;
    lvv_p.root = lvv_box(panel, w, h, 0x000000);
    lv_obj_add_flag(lvv_p.root, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_center(lvv_p.root);
    lv_obj_add_flag(lvv_p.root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lvv_p.root, lvv_touch, LV_EVENT_CLICKED, (void *)0);
    lv_obj_add_event_cb(lvv_p.root, lvv_gone, LV_EVENT_DELETE, NULL);
    lvv_p.panel_w = (unsigned)w;
    lvv_p.panel_h = (unsigned)h;

    lvv_p.screen = lvv_box(lvv_p.root, 1, 1, 0x000000);
    lv_obj_set_style_bg_opa(lvv_p.screen, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(lvv_p.screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(lvv_p.screen);
    lv_obj_add_event_cb(lvv_p.screen, lvv_paint, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(lvv_p.screen, lvv_covers, LV_EVENT_COVER_CHECK, NULL);

    lvv_p.list = lvv_box(lvv_p.root, w, h, 0x14161b);
    lv_obj_add_flag(lvv_p.list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(lvv_p.list, LV_DIR_VER);

    lvv_p.note = lvv_label(lvv_p.root, "");
    if (lvv_p.note) {
        lv_obj_set_width(lvv_p.note, w - 20);
        lv_obj_set_style_text_align(lvv_p.note, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(lvv_p.note);
    }

    /* Over the film: what is playing at the top, the big buttons in the middle, the line and the rest at the bottom. */
    bool big = w >= 200 && h >= 200;
    int side = big ? 40 : 28, gap = big ? 6 : 3, strip = side + gap * 2, line = big ? 28 : 20;
    lvv_p.top = lvv_box(lvv_p.root, w, strip, 0x14161b);
    lv_obj_set_style_bg_opa(lvv_p.top, LV_OPA_70, 0);
    lvv_button(lvv_p.top, gap, gap, side, side, NULL, LVV_DO_FILMS);
    lvv_p.title = lvv_label(lvv_p.top, "");
#if LV_USE_LABEL
    lv_label_set_long_mode(lvv_p.title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(lvv_p.title, w - side - gap * 4, lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.title, LV_PART_MAIN)));
    lv_obj_align(lvv_p.title, LV_ALIGN_LEFT_MID, side + gap * 3, 0);
#endif

    int most = big ? 68 : 40, small = big ? 50 : 32, apart = w >= 300 ? 34 : big ? 18 : 8;
    lvv_p.middle = lvv_box(lvv_p.root, most + (small + apart) * 2, most, 0x000000);
    lv_obj_set_style_bg_opa(lvv_p.middle, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(lvv_p.middle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(lvv_p.middle, LV_ALIGN_CENTER, 0, (strip - (line + strip)) / 2);
    lvv_button(lvv_p.middle, 0, (most - small) / 2, small, small, "-10", LVV_DO_BACK);
    lvv_p.play_button = lvv_button(lvv_p.middle, small + apart, 0, most, most, NULL, LVV_DO_PAUSE);
    lvv_button(lvv_p.middle, small + apart * 2 + most, (most - small) / 2, small, small, "+10", LVV_DO_ON);

    lvv_p.bar = lvv_box(lvv_p.root, w, line + strip, 0x14161b);
    lv_obj_set_style_bg_opa(lvv_p.bar, LV_OPA_70, 0);
    lv_obj_align(lvv_p.bar, LV_ALIGN_BOTTOM_MID, 0, 0);
    int edge = big ? 14 : 8, thick = big ? 6 : 4, dot = big ? 16 : 10;
    lvv_p.track = lvv_box(lvv_p.bar, w - edge * 2, line, 0x000000); /* tall, so a finger finds it */
    lv_obj_set_style_bg_opa(lvv_p.track, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(lvv_p.track, edge, 0);
    lv_obj_add_flag(lvv_p.track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(lvv_p.track, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_ext_click_area(lvv_p.track, 6);
    lv_obj_add_event_cb(lvv_p.track, lvv_drag, LV_EVENT_ALL, NULL);
    lv_obj_t *groove = lvv_box(lvv_p.track, w - edge * 2, thick, 0x4a5060);
    lvv_p.line = lvv_box(lvv_p.track, 0, thick, 0xff8a1f);
    lvv_p.knob = lvv_box(lvv_p.track, dot, dot, 0xff8a1f);
    lv_obj_t *parts[3] = { groove, lvv_p.line, lvv_p.knob };
    for (int i = 0; i < 3; i++) {
        lv_obj_remove_flag(parts[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(parts[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_align(parts[i], LV_ALIGN_LEFT_MID, i == 2 ? -dot / 2 : 0, 0);
    }
    lvv_button(lvv_p.bar, gap, line + gap, side, side, NULL, LVV_DO_QUIETER);
    int loud = w >= 300 ? 34 : 0; /* on a wide panel, how loud it is stands between the two */
    lvv_button(lvv_p.bar, gap * 2 + side + loud, line + gap, side, side, NULL, LVV_DO_LOUDER);
    lvv_p.loud = loud ? lvv_label(lvv_p.bar, "") : NULL;
    lvv_p.full_button = lvv_button(lvv_p.bar, w - gap - side, line + gap, side, side, NULL, LVV_DO_FULL);
    lvv_p.time = lvv_label(lvv_p.bar, "");
#if LV_USE_LABEL
    if (lvv_p.loud) {
        lv_obj_set_width(lvv_p.loud, loud + gap);
        lv_obj_set_style_text_align(lvv_p.loud, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(lvv_p.loud, LV_ALIGN_BOTTOM_LEFT, gap + side, -(strip - lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.loud, LV_PART_MAIN))) / 2);
    }
    int left = gap * 3 + side * 2 + loud, wide = w - gap * 2 - side - left;
    lv_obj_set_width(lvv_p.time, wide);
    lv_obj_set_style_text_align(lvv_p.time, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lvv_p.time, LV_ALIGN_BOTTOM_LEFT, left, -(strip - lv_font_get_line_height(lv_obj_get_style_text_font(lvv_p.time, LV_PART_MAIN))) / 2);
#endif
    lvv_p.held_ms = -1;
    lvv_buttons(false);
}

static void lvv_show_list(void)
{
    lvv_p.shown_version = lvv_p.films_version;
    lv_obj_clean(lvv_p.list);
    int w = lv_obj_get_width(lvv_p.list), row = 44;
    xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
    for (uint32_t i = 0; i < lvv_p.film_count; i++) {
        lv_obj_t *l = lvv_button(lvv_p.list, 6, 6 + (int)i * (row + 6), w - 12, row, lvv_p.films[i].name, LVV_DO_FILM + (intptr_t)i);
#if LV_USE_LABEL
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_size(l, w - 28, lv_font_get_line_height(lv_obj_get_style_text_font(l, LV_PART_MAIN)));
#else
        (void)l;
#endif
    }
    xSemaphoreGive(lvv_p.lock);
}

static void lvv_no_front(void)
{
    free(lvv_p.front);
    free(lvv_p.room);
    lvv_p.front = NULL;
    lvv_p.room = NULL;
    lvv_p.front_size = 0;
}

/* Works out how big the film is drawn, and gets the memory for it. */
static void lvv_size_up(const lvv_t *f)
{
    lvv_p.film_w = f->w;
    lvv_p.film_h = f->h;
    lvv_p.fit_full = lvv_p.full;
    lvv_p.fit = lvv_fit(f->w, f->h, (int)lvv_p.panel_w, (int)lvv_p.panel_h, lvv_p.fit_full);
    size_t panel = (size_t)lvv_p.panel_w * lvv_p.panel_h * 2, film = (size_t)f->w * f->h * 2;
    if (lvv_p.front_size != panel) {
        lvv_no_front();
        lvv_p.room = (uint32_t *)heap_caps_malloc_prefer(lvv_p.panel_w * 8, 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        lvv_p.front = lvv_p.room ? (uint16_t *)lvv_big(panel) : NULL;
        if (lvv_p.front) lvv_p.front_size = panel;
        else { /* a big panel and little memory: its own size will have to do */
            lvv_p.front = (uint16_t *)lvv_big(film);
            lvv_p.front_size = lvv_p.front ? film : 0;
            lvv_p.fit = lvv_fit(f->w, f->h, f->w, f->h, false);
        }
    }
    lvv_p.no_room = !lvv_p.front;
    memset(&lvv_p.image, 0, sizeof(lvv_p.image));
    lvv_p.image.header.magic = LV_IMAGE_HEADER_MAGIC;
    lvv_p.image.header.cf = LV_COLOR_FORMAT_RGB565;
    lvv_p.image.header.w = (uint32_t)lvv_p.fit.w;
    lvv_p.image.header.h = (uint32_t)lvv_p.fit.h;
    lvv_p.image.header.stride = (uint32_t)lvv_p.fit.w * 2;
    lvv_p.image.data = (const uint8_t *)lvv_p.front;
    lvv_p.image.data_size = (uint32_t)lvv_p.fit.w * (uint32_t)lvv_p.fit.h * 2;
    lv_obj_set_size(lvv_p.screen, lvv_p.fit.w, lvv_p.fit.h);
    lv_obj_center(lvv_p.screen);
    lv_obj_update_layout(lvv_p.screen);
    lv_obj_invalidate(lvv_p.root);
}

/* Copies what changed from the player's picture to the one LVGL draws, enlarged to fit the panel. */
static void lvv_take_picture(void)
{
    if (!lvv_swap(&lvv_p.picture, 1, 2)) return;
    int64_t begun_at = esp_timer_get_time();
    lvv_t *f = lvv_p.f;
    if (!lvv_p.front || f->w != lvv_p.film_w || f->h != lvv_p.film_h || lvv_p.full != lvv_p.fit_full) {
        lvv_size_up(f);
        for (int row = 0; row < f->h / 16; row++) lvv_p.x1[row] = 0, lvv_p.x2[row] = f->w;
    }
    lv_area_t all, a, sum = { 0, 0, -1, -1 };
    lv_obj_get_coords(lvv_p.screen, &all);
    for (int row = 0; lvv_p.front && row < f->h / 16; row++) {
        int part[4] = { lvv_p.x1[row], row * 16, lvv_p.x2[row], row * 16 + 16 };
        if (part[0] >= part[2]) continue;
        lvv_enlarge(f->pixels, f->w, f->h, lvv_p.front, &lvv_p.fit, part, lvv_p.room);
        lvv_p.x1[row] = 0xffff;
        lvv_p.x2[row] = 0;
        if (part[0] >= part[2] || part[1] >= part[3]) continue; /* in the part that is cut off */
        a.x1 = all.x1 + part[0];
        a.x2 = all.x1 + part[2] - 1;
        a.y1 = all.y1 + part[1];
        a.y2 = all.y1 + part[3] - 1;
        /* For every piece LVGL goes through all it has on the screen, which costs as much as thousands of pixels. So rows are put together. */
        lv_area_t both = { LV_MIN(a.x1, sum.x1), LV_MIN(a.y1, sum.y1), LV_MAX(a.x2, sum.x2), LV_MAX(a.y2, sum.y2) };
        if (sum.x2 < 0) sum = a;
        else if (lv_area_get_size(&both) < lv_area_get_size(&sum) + lv_area_get_size(&a) + LVV_WASTE) sum = both;
        else {
            lv_obj_invalidate_area(lvv_p.screen, &sum);
            sum = a;
        }
    }
    if (sum.x2 >= 0) lv_obj_invalidate_area(lvv_p.screen, &sum);
    lvv_p.copy_us += (uint32_t)(esp_timer_get_time() - begun_at);
    __atomic_store_n(&lvv_p.picture, 0, __ATOMIC_RELEASE);
}

static bool lvv_begin(const lvv_player_setup_t *setup)
{
    static bool tried;
    if (tried) return lvv_p.play != NULL;
    tried = true;
    lvv_p.setup = *setup;
    lvv_p.sock = lvv_p.file = -1;
    lvv_p.volume = 60;
    lvv_p.cards = (lvv_card_t *)lvv_big(sizeof(lvv_card_t) * LVV_FILMS);
    lvv_p.films = (lvv_film_t *)lvv_big(sizeof(lvv_film_t) * LVV_FILMS);
    lvv_p.incoming = (lvv_film_t *)lvv_big(sizeof(lvv_film_t) * LVV_FILMS);
    if (!lvv_p.films || !lvv_p.incoming || !lvv_p.cards) {
        LV_LOG_WARN("lvv: films need a board with PSRAM, turned on in its settings");
        return false;
    }
    memset(lvv_p.films, 0, sizeof(lvv_film_t) * LVV_FILMS);
    uint8_t mac[6] = { 0 };
    esp_efuse_mac_get_default(mac);
    snprintf(lvv_p.id, sizeof(lvv_p.id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    lvv_p.lock = xSemaphoreCreateMutex();
    lvv_p.orders = xQueueCreate(8, sizeof(lvv_order_t));
    /* On the Wi-Fi core, so LVGL keeps the other one to itself. */
    TaskHandle_t play = NULL;
    if (!lvv_p.lock || !lvv_p.orders || xTaskCreatePinnedToCore(lvv_play_task, "lvv_play", 4096, NULL, 2, &play, 0) != pdPASS) return false;
    lvv_p.play = play;
    xTaskCreatePinnedToCore(lvv_sound_task, "lvv_sound", 3072, NULL, 6, NULL, 0);
    xTaskCreatePinnedToCore(lvv_net_task, "lvv_net", 7168, NULL, 3, NULL, 0);
    return true;
}

void lvv_player_run(lv_obj_t *panel, const lvv_player_setup_t *setup)
{
    /* The card was pulled out. LCD Wizard is about to let go of it, so ours must be closed first. */
    if (card_going && card_going() && !lvv_p.card_out) {
        lvv_p.card_out = true;
        for (int i = 0; i < 300 && (lvv_p.card_busy || lvv_p.card_listing || lvv_p.file > 0); i++) vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }
    if (!panel) return;
    bool works = lvv_begin(setup);
    if (!lvv_p.root) lvv_build(panel);
    if (!lvv_p.root) return;
    if (!works) {
        lvv_text(lvv_p.note, "Films need a board with PSRAM. Turn PSRAM on in the board settings.");
        return;
    }
    if (lvv_p.active && !lvv_p.paused && lv_obj_get_screen(lvv_p.root) != lv_screen_active()) lvv_p.paused = true;
    /* Music that is started during a film takes the sound chip, so the film makes way. */
    if (lvv_p.sound_open && !lvv_p.quit && audio_is_playing && audio_is_playing()) lvv_player_stop();
    lvv_take_picture();

    static uint32_t last;
    if (lv_tick_elaps(last) < 200) return;
    last = lv_tick_get();
    bool film = lvv_p.active;
    if (!film && lvv_p.front) {
        lvv_no_front();
        lv_obj_invalidate(lvv_p.screen);
    }
    if (!film && lvv_p.shown_version != lvv_p.films_version) lvv_show_list();
    int status = lvv_p.status;
    bool list = !film && lvv_p.film_count && status < LVV_NO_MEMORY;
    lvv_hide(lvv_p.list, film || !list);
    static char shown[16];
    static bool was_paused;
    if (film && strcmp(shown, lvv_p.film) != 0) { /* a film has just begun: show that there are buttons */
        strncpy(shown, lvv_p.film, sizeof(shown) - 1);
        xSemaphoreTake(lvv_p.lock, portMAX_DELAY);
        for (uint32_t i = 0; i < lvv_p.film_count; i++) if (strcmp(lvv_p.films[i].id, shown) == 0) lvv_text(lvv_p.title, lvv_p.films[i].name);
        xSemaphoreGive(lvv_p.lock);
        lvv_p.held_ms = -1;
        lvv_buttons(true);
        lvv_p.touched = lv_tick_get();
    }
    if (!film) shown[0] = 0;
    else if (lvv_p.waiting || !lvv_p.playing) lvv_p.touched = lv_tick_get(); /* the time to read them starts with the picture */
    if (!film || (!lvv_p.paused && lv_tick_elaps(lvv_p.touched) > 4000)) lvv_buttons(false);
    if (was_paused != lvv_p.paused) {
        was_paused = lvv_p.paused;
        lv_obj_invalidate(lvv_p.play_button);
    }
    const char *note = film ? (lvv_p.waiting || !lvv_p.playing ? "Loading" : "")
        : list ? ""
        : status == LVV_NO_WIFI ? "Waiting for Wi-Fi, or an SD card with films"
        : status == LVV_LOOKING ? "Looking for ESP32_Media_Encoder on your computer"
        : status == LVV_BAD_CODE ? "This board is not known. Export my_animations.cpp again."
        : status == LVV_NO_MEMORY ? "Not enough memory for that film"
        : status == LVV_NO_FILM ? "That film is not answering"
        : status == LVV_CARD_GONE ? "The SD card was taken out"
        : status == LVV_BAD_FILM ? "That film on the SD card is damaged. Copy it again."
        : lvv_p.films_version ? "No films for this size of panel yet" : "Loading";
    lvv_text(lvv_p.note, note);
    if (film && !lv_obj_has_flag(lvv_p.bar, LV_OBJ_FLAG_HIDDEN)) {
        if (lvv_p.held && lv_tick_elaps(lvv_p.held) > 1000) lvv_p.held = 0, lvv_p.held_ms = -1; /* the film has got there by now */
        uint32_t ms = lvv_p.held_ms >= 0 ? (uint32_t)lvv_p.held_ms : lvv_p.now_ms, s = ms / 1000, all = lvv_p.length_ms / 1000;
        char t[48];
        if (all) snprintf(t, sizeof(t), "%lu:%02lu / %lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60), (unsigned long)(all / 60), (unsigned long)(all % 60));
        else snprintf(t, sizeof(t), "Live");
        lvv_text(lvv_p.time, t);
        snprintf(t, sizeof(t), "%ld", (long)lvv_p.volume);
        lvv_text(lvv_p.loud, t);
        int32_t x = lvv_p.length_ms ? (int32_t)((uint64_t)lv_obj_get_width(lvv_p.track) * (ms < lvv_p.length_ms ? ms : lvv_p.length_ms) / lvv_p.length_ms) : 0;
        lv_obj_set_width(lvv_p.line, x);
        lv_obj_align(lvv_p.knob, LV_ALIGN_LEFT_MID, x - lv_obj_get_width(lvv_p.knob) / 2, 0);
        lvv_hide(lvv_p.knob, !lvv_p.length_ms);
    }
}

#else /* not an ESP32: nothing to play on */

void lvv_player_run(lv_obj_t *panel, const lvv_player_setup_t *setup) { (void)panel; (void)setup; }
void lvv_player_play(const char *id, uint32_t ms) { (void)id; (void)ms; }
void lvv_player_pause(bool pause) { (void)pause; }
void lvv_player_skip(int seconds) { (void)seconds; }
void lvv_player_volume(int percent) { (void)percent; }
void lvv_player_stop(void) {}
void lvv_player_full(bool full) { (void)full; }

#endif
