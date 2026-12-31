#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <SPI.h>
#include <esp_heap_caps.h>
#include <lvgl.h>
#include "hardware.h"
#include "lcd_pins.h"
#include "screen.h"

#define LINES 40
#define SD_SELECT 38

static Arduino_DataBus *bus = new Arduino_ESP32SPI(LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI, LCD_MISO);
static Arduino_GFX *gfx = new Arduino_ST7789(bus, LCD_RST, LCD_ROTATION, true /* IPS */);
screen_count_t screen_count;

static uint32_t hz = 40000000;
void screen_speed(uint8_t mhz) { hz = mhz * 1000000u; }

static void command(uint8_t c, uint16_t from, uint16_t to)
{
    digitalWrite(LCD_DC, LOW);
    SPI.write(c);
    digitalWrite(LCD_DC, HIGH);
    SPI.write16(from);
    SPI.write16(to);
}

// Pictures go out through SPI, the same driver the SD card uses, so there is only one owner of the shared wires.
// (gfx has a driver of its own on them, which knows nothing of the card. It only starts the panel up.)
static void send(int x1, int y1, int x2, int y2, const void *px)
{
    SPI.beginTransaction(SPISettings(hz, MSBFIRST, SPI_MODE0));
    // On this screen's board the card's select wire goes through a transistor with a 4.7K pull-up, so it lets go slowly.
    // Without a pause the first of the picture would reach the card as well.
    digitalWrite(SD_SELECT, HIGH);
    delayMicroseconds(5);
    digitalWrite(LCD_CS, LOW);
    command(0x2A, x1, x2);
    command(0x2B, y1, y2);
    digitalWrite(LCD_DC, LOW);
    SPI.write(0x2C);
    digitalWrite(LCD_DC, HIGH);
    SPI.writePixels(px, (x2 - x1 + 1) * (y2 - y1 + 1) * 2);
    digitalWrite(LCD_CS, HIGH);
    SPI.endTransaction();
}

void screen_shake(void)
{
    static uint16_t line[SCREEN_WIDTH * 4];
    for (int i = 0; i < SCREEN_WIDTH * 4; i++) line[i] = esp_random() & 0x0841;
    for (int y = 0; y < SCREEN_HEIGHT; y += 4) send(0, y, SCREEN_WIDTH - 1, y + 3, line);
}

void screen_again(void)
{
    if (lv_is_initialized() && lv_display_get_default() && lv_screen_active()) lv_obj_invalidate(lv_screen_active());
}

// The SD card is on these same wires, so the two take turns.
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uint32_t w = a->x2 - a->x1 + 1, h = a->y2 - a->y1 + 1;
    panel_bus_take();
    uint32_t t = micros();
    send(a->x1, a->y1, a->x2, a->y2, px);
    screen_count.sent_us += micros() - t;
    panel_bus_give();
    screen_count.pixels += w * h;
    if (lv_display_flush_is_last(d)) screen_count.pictures++;
    lv_display_flush_ready(d);
}

static uint32_t tick(void) { return (uint32_t)millis(); }

bool screen_begin(void)
{
    if (!gfx->begin()) return false;
    gfx->fillScreen(0);
    pinMode(LCD_BL_PIN, OUTPUT);
    digitalWrite(LCD_BL_PIN, LCD_BL_ON_LEVEL);

    lv_init();
    lv_tick_set_cb(tick);
    const size_t size = LCD_H_RES * LINES * 2;
    uint8_t *one = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    uint8_t *two = (uint8_t *)heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!one || !two) return false;
    lv_display_t *d = lv_display_create(SCREEN_WIDTH, SCREEN_HEIGHT);
    lv_display_set_flush_cb(d, flush);
    lv_display_set_buffers(d, one, two, size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    return true;
}
