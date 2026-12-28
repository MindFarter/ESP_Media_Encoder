// Plays the test sounds through ESP8266Audio, the library LCD Wizard uses.
#pragma once
#include <stdint.h>

enum { SOUND_CLICK, SOUND_MP3, SOUND_VARIABLE, SOUND_FLAC, SOUNDS };
extern const char *const sound_name[SOUNDS];

void sound_begin(void);
void sound_play(int which);

typedef struct {
    bool failed;       // the decoder would not start
    uint32_t rate;     // samples a second in the file
    uint32_t heard;    // samples handed to the sound chip
    uint32_t took_ms;  // since the first one
    uint32_t gaps;     // times the sound chip was kept waiting
} sound_count_t;
extern volatile sound_count_t sound_count;

// The film player looks for these two, as it does in an LCD Wizard project, so music and films take turns.
extern "C" {
bool audio_is_playing(void);
void audio_stop(void);
}
