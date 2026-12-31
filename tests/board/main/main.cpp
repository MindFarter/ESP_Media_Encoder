// A small LCD Wizard style project: one panel, LVGL on core 1, and a pretend sound chip that keeps real time.
// Prints what the player is doing, and sends a picture of the screen to the test every two seconds.
#include "src/ui/ui.h"
#include <atomic>
#include <esp_eth.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <dirent.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <fcntl.h>
#include <freertos/semphr.h>
#include <unistd.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <stdio.h>
#include <string.h>

#define W 320 // held sideways, like the board in VideoTestUI
#define H 240
lv_obj_t *ui_FilmPanel, *ui_Worker;
static uint16_t *screen;
static std::atomic<uint32_t> heard, loud, opened, gaps, pixels;
static int64_t sound_due;
static volatile int64_t flashed, beeped; // the test film flashes and beeps together

static void together(void)
{
    if (!flashed || !beeped) return;
    int64_t apart = flashed - beeped;
    if (apart > 1000000) { beeped = 0; return; } // not a pair: wait for the older one's partner
    if (apart < -1000000) { flashed = 0; return; }
    printf("BOARD sync %lld\n", apart / 1000);
    flashed = 0;
    beeped = 0;
}

// ---- LCD Wizard's side of the SD card, as its export for a card on the screen's wires does it ----
static SemaphoreHandle_t bus;
static std::atomic<int> without_lock, open_files, left_open;
static volatile bool card_in, card_out, pull_card, music;
static volatile uint32_t card_n;
static wl_handle_t card_wl;
extern "C" {
void panel_bus_take(void) { xSemaphoreTake(bus, portMAX_DELAY); }
void panel_bus_give(void) { xSemaphoreGive(bus); }
bool card_present(void) { return card_in; }
bool card_going(void) { return card_out; }
uint32_t card_rev(void) { return card_n; }
bool audio_is_playing(void) { return music; }
void audio_stop(void);
// Every use of the card is caught here, to see that the lock is held. Network sockets have high numbers.
static void check(void) { if (bus && xSemaphoreGetMutexHolder(bus) != xTaskGetCurrentTaskHandle()) without_lock++; }
int __real_open(const char *p, int f, ...);
int __wrap_open(const char *p, int f, ...) { bool card = strncmp(p, "/sd", 3) == 0; if (card) check(); int fd = __real_open(p, f, 0666); if (card && fd >= 0) open_files++; return fd; }
ssize_t __real_read(int fd, void *d, size_t n);
ssize_t __wrap_read(int fd, void *d, size_t n) { if (fd > 2 && fd < LWIP_SOCKET_OFFSET) check(); return __real_read(fd, d, n); }
off_t __real_lseek(int fd, off_t at, int how);
off_t __wrap_lseek(int fd, off_t at, int how) { check(); return __real_lseek(fd, at, how); }
int __real_close(int fd);
int __wrap_close(int fd) { if (fd > 2 && fd < LWIP_SOCKET_OFFSET) { check(); open_files--; } return __real_close(fd); }
DIR *__real_opendir(const char *p);
DIR *__wrap_opendir(const char *p) { check(); DIR *d = __real_opendir(p); if (d) open_files++; return d; }
struct dirent *__real_readdir(DIR *d);
struct dirent *__wrap_readdir(DIR *d) { check(); return __real_readdir(d); }
int __real_closedir(DIR *d);
int __wrap_closedir(DIR *d) { check(); open_files--; return __real_closedir(d); }
FILE *__real_fopen(const char *p, const char *m);
FILE *__wrap_fopen(const char *p, const char *m) { if (strncmp(p, "/sd", 3) == 0) check(); return __real_fopen(p, m); }
}
static void card_begin(void)
{
    esp_vfs_fat_mount_config_t c = {};
    c.max_files = 5;
    c.allocation_unit_size = 4096;
    card_in = esp_vfs_fat_spiflash_mount_rw_wl("/sd", "card", &c, &card_wl) == ESP_OK;
    if (card_in) card_n = card_n + 1;
    printf("BOARD card %s\n", card_in ? "in" : "none");
}
// From the main loop: a card that is pulled out is let go of on the next pass, like LCD Wizard's card_watch().
static void card_watch(void)
{
    if (card_out) {
        left_open += open_files.load();
        card_out = false;
        esp_vfs_fat_spiflash_unmount_rw_wl("/sd", card_wl);
        printf("BOARD card out, files left open %d\n", left_open.load());
    } else if (pull_card && card_in) {
        card_in = false;
        card_out = true;
    } else if (!pull_card && !card_in && card_n) card_begin();
}

static std::atomic<int> clashes; // our sound chip opened while the music still had it
bool lvv_sound_open(int rate) { sound_due = esp_timer_get_time(); if (music) clashes++; opened++; return rate == 32000; }
void lvv_sound_close(void) { opened--; }
bool lvv_sound_write(const int16_t *s, size_t n)
{
    int64_t now = esp_timer_get_time();
    if (now > sound_due + 100000) { gaps++; sound_due = now; }
    static int64_t noisy;
    for (size_t i = 0; i < n; i++) if (s[i * 2] > 700) {
        int64_t at = sound_due + (int64_t)i * 1000000 / 32000;
        if (at - noisy > 500000) { beeped = at; together(); }
        noisy = at;
    }
    sound_due += (int64_t)n * 1000000 / 32000;
    heard += n;
    for (size_t i = 0; i < n * 2; i++) if (s[i] > 500 || s[i] < -500) loud++;
    // 45 ms fits in the chip's own memory before a write has to wait
    if (sound_due - now > 45000) vTaskDelay(pdMS_TO_TICKS((sound_due - now - 45000) / 1000) + 1);
    return true;
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *p = (const uint16_t *)px;
    panel_bus_take();
    int w = a->x2 - a->x1 + 1;
    for (int y = a->y1; y <= a->y2; y++, p += w) memcpy(screen + y * W + a->x1, p, w * 2);
    static bool bright;
    if (a->x1 <= W / 2 && a->x2 >= W / 2 && a->y1 <= 150 && a->y2 >= 150) { // between the buttons
        bool now = (screen[150 * W + W / 2] >> 5 & 63) > 32;
        if (now && !bright) { flashed = esp_timer_get_time(); together(); }
        bright = now;
    }
    pixels += w * (a->y2 - a->y1 + 1);
    panel_bus_give();
    lv_display_flush_ready(d);
}

// The test's finger: "x y" sent to port 9556 is a tap there
static std::atomic<int> tap_x, tap_y, tap;
static void fingers(void *)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in me = {};
    me.sin_family = AF_INET;
    me.sin_port = htons(9556);
    bind(s, (sockaddr *)&me, sizeof(me));
    for (char b[32];;) {
        ssize_t n = recv(s, b, sizeof(b) - 1, 0);
        int x, y;
        if (n <= 0) continue;
        b[n] = 0;
        if (strcmp(b, "pull") == 0) pull_card = true;
        if (strcmp(b, "push") == 0) pull_card = false;
        if (strcmp(b, "music") == 0) music = true;
        if (sscanf(b, "%d %d", &x, &y) != 2) continue;
        tap_x = x, tap_y = y, tap = 1;
        vTaskDelay(pdMS_TO_TICKS(150));
        tap = 0;
    }
}
static void read_finger(lv_indev_t *, lv_indev_data_t *d)
{
    d->point.x = tap_x;
    d->point.y = tap_y;
    d->state = tap ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// LCD Wizard's player stops a moment after it is asked to
static volatile bool stop_music;
void audio_stop(void) { stop_music = true; }
static void musician(void *) { for (;;) { vTaskDelay(pdMS_TO_TICKS(150)); if (stop_music) { music = false; stop_music = false; } } }

static void report(void *)
{
    for (int i = 0;; i++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        printf("BOARD lock=%d leftopen=%d clashes=%d stack=%u\n", without_lock.load(), left_open.load(), clashes.load(), (unsigned)uxTaskGetStackHighWaterMark(xTaskGetHandle("lvv_net")));
        printf("BOARD heard=%lu loud=%lu open=%lu gaps=%lu pixels=%lu inside=%u psram=%u\n", (unsigned long)heard.load(), (unsigned long)loud.load(), (unsigned long)opened.load(),
               (unsigned long)gaps.load(), (unsigned long)pixels.exchange(0), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        if (i % 2) continue;
        int s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in to = {};
        to.sin_family = AF_INET;
        to.sin_port = htons(9555);
        to.sin_addr.s_addr = inet_addr("10.0.2.2");
        if (connect(s, (sockaddr *)&to, sizeof(to)) == 0) for (size_t at = 0; at < W * H * 2;) {
            ssize_t n = send(s, (char *)screen + at, W * H * 2 - at, 0);
            if (n <= 0) break;
            at += n;
        }
        close(s);
    }
}

extern "C" void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_config_t nc = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&nc);
    eth_mac_config_t mc = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t pc = ETH_PHY_DEFAULT_CONFIG();
    pc.autonego_timeout_ms = 100;
    esp_eth_config_t ec = ETH_DEFAULT_CONFIG(esp_eth_mac_new_openeth(&mc), esp_eth_phy_new_dp83848(&pc));
    esp_netif_ip_info_t ip = {};
    ip.ip.addr = inet_addr("10.0.2.15");
    ip.gw.addr = inet_addr("10.0.2.2");
    ip.netmask.addr = inet_addr("255.255.255.0");
    esp_netif_dhcpc_stop(netif);
    esp_netif_set_ip_info(netif, &ip);
    esp_eth_handle_t eth;
    ESP_ERROR_CHECK(esp_eth_driver_install(&ec, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));

    bus = xSemaphoreCreateMutex();
    card_begin();
    screen = (uint16_t *)heap_caps_calloc(W * H, 2, MALLOC_CAP_SPIRAM);
    lv_init();
    lv_tick_set_cb([]() -> uint32_t { return (uint32_t)(esp_timer_get_time() / 1000); });
    lv_display_t *d = lv_display_create(W, H);
    static uint8_t buf[W * 40 * 2];
    lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    ui_FilmPanel = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(ui_FilmPanel);
    lv_obj_set_size(ui_FilmPanel, W, H);
    for (int i = 0; i < 100; i++) { user_loop(); lv_timer_handler(); vTaskDelay(5); } // before there is a network
    ESP_ERROR_CHECK(esp_eth_start(eth));
    xTaskCreatePinnedToCore(report, "report", 4096, NULL, 1, NULL, 1);
    xTaskCreatePinnedToCore(musician, "musician", 2048, NULL, 1, NULL, 1);
    xTaskCreatePinnedToCore(fingers, "fingers", 3072, NULL, 1, NULL, 1);
    lv_indev_t *finger = lv_indev_create();
    lv_indev_set_type(finger, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(finger, read_finger);
    int64_t worst = 0;
    for (uint32_t n = 0;; n++) { // the same order as LCD Wizard's own loop()
        card_watch();
        int64_t t = esp_timer_get_time();
        user_loop();
        t = esp_timer_get_time() - t;
        if (t > worst) worst = t;
        if (n % 1000 == 999) { printf("BOARD longest user_loop %lld us\n", worst); worst = 0; }
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}
