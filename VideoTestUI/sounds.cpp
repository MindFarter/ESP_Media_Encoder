#include <Arduino.h>
#include <AudioFileSourcePROGMEM.h>
#include <AudioGeneratorFLAC.h>
#include <AudioGeneratorMP3.h>
#include <AudioGeneratorWAV.h>
#include <AudioOutputI2S.h>
#include "board.h"
#include "sounds.h"

extern "C" const uint8_t media_click[], media_click_end[], media_mp3[], media_mp3_end[], media_variable[], media_variable_end[], media_flac[], media_flac_end[];

const char *const sound_name[SOUNDS] = { "Button click (WAV)", "MP3, 256 kbps", "MP3, variable", "FLAC, lossless" };
volatile sound_count_t sound_count;
static volatile bool playing, stop_now;
static volatile int wanted = -1;

static const int BUFFERS = 8, WORDS = 256; // about 46 ms, as LCD Wizard sets it up

class Output : public AudioOutputI2S
{
public:
    Output() { SetBuffers(BUFFERS, WORDS * 4); SetPinout(DAC_BCLK, DAC_LRCLK, DAC_DIN); SetGain(0.6f); }
    bool SetRate(int hz) override { sound_count.rate = hz; return AudioOutputI2S::SetRate(hz); }
    bool ConsumeSample(int16_t s[2]) override
    {
        if (!AudioOutputI2S::ConsumeSample(s)) return false;
        uint32_t heard = sound_count.heard;
        sound_count.heard = heard + 1;
        if (heard % 128) return true; // asking for the time for every sample would be slow
        uint32_t now = millis(), rate = sound_count.rate;
        if (!heard) first = now;
        // The chip has played everything it was given if more time has passed than the sound lasts.
        else if (rate && (uint64_t)(now - first - lost) * rate > (uint64_t)heard * 1000 + rate * 3) {
            sound_count.gaps = sound_count.gaps + 1;
            lost = now - first - (uint32_t)((uint64_t)heard * 1000 / rate);
        }
        sound_count.took_ms = now - first;
        return true;
    }
private:
    uint32_t first = 0, lost = 0;
};

static void play(int which)
{
    struct { const uint8_t *from, *to; } files[SOUNDS] = { { media_click, media_click_end }, { media_mp3, media_mp3_end }, { media_variable, media_variable_end }, { media_flac, media_flac_end } };
    AudioFileSourcePROGMEM source(files[which].from, files[which].to - files[which].from);
    Output *out = new Output();
    AudioGenerator *g = which == SOUND_CLICK ? (AudioGenerator *)new AudioGeneratorWAV() : which == SOUND_FLAC ? (AudioGenerator *)new AudioGeneratorFLAC() : new AudioGeneratorMP3();
    if (g->begin(&source, out)) {
        while (!stop_now && g->isRunning() && g->loop()) vTaskDelay(1);
        if (!stop_now) vTaskDelay(pdMS_TO_TICKS(60)); // let the last of it be heard
    } else sound_count.failed = true;
    g->stop();
    delete g;
    delete out;
}

static void task(void *)
{
    for (;;) {
        if (wanted < 0) {
            playing = false;
            stop_now = false;
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        int which = wanted;
        wanted = -1;
        stop_now = false;
        playing = true;
        sound_count.failed = false;
        sound_count.rate = 0;
        sound_count.heard = 0;
        sound_count.took_ms = 0;
        sound_count.gaps = 0;
        play(which);
    }
}

static TaskHandle_t handle;
void sound_begin(void) { xTaskCreatePinnedToCore(task, "sounds", 12288, NULL, 2, &handle, 1); }

void sound_play(int which)
{
    stop_now = true;
    wanted = which;
    playing = true; // from now, so nobody takes the sound chip in between
    xTaskNotifyGive(handle);
}

bool audio_is_playing(void) { return playing; }
void audio_stop(void)
{
    wanted = -1;
    stop_now = true;
}
