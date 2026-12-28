/* VideoTestUI: tries out everything ESP32_Media_Encoder makes, on a real board.
 *
 * Board: Waveshare ESP32-S3-Pico + 2" capacitive touch LCD (ST7789, CST816S, SD slot) + PCM5102A sound chip
 * MIT licence, (c) 2026 MindFarter. The film and icons have their own licences: see README.md. */
#include <Arduino.h>
#include <lvgl.h>
#include "card_film.h"
#include "hardware.h"
#include "my_player.h"
#include "pages.h"
#include "screen.h"
#include "sounds.h"
#include "test_numbers.h"
#include "tests.h"
#include "touch.h"
#include "wifi_setup.h"

void setup()
{
    Serial.begin(115200);
    Serial.setTxTimeoutMs(1); // never wait for a computer that is not listening
    delay(100);
    Serial.println("VideoTestUI starting");
    if (!psramFound()) Serial.println("No PSRAM was found. Films cannot play without it.");
    card_first();
    while (!screen_begin()) { Serial.println("The screen did not start."); delay(2000); }
    touch_hw_init();
    touch_lvgl_init();
    hw_init(); // the SD card, once the screen has started the wires they share
    sound_begin();
    pages_begin();
    wifi_setup_begin();
    Serial.println("Ready");
}

void loop()
{
    uint32_t t = micros();
    hw_poll(millis());
    user_loop(); // my_animations.cpp: the animations and the film player
    if (card_going()) { // taken out: nothing of ours may still be open on it
        card_film_let_go();
        card_let_go();
    }
    test_film_t f;
    test_film(&f);
    card_film_poll(!f.active && !audio_is_playing());
    wifi_setup_poll();
    tests_poll();
    pages_poll();
    lv_timer_handler();
    tests_loop_took(micros() - t);
    delay(2);
}
