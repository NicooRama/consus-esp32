#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Mic (ES7210) and speaker (ES8311) share one full-duplex I2S bus, so both run at
// the same format: 16 kHz, 16-bit, 2 slots. The two slots carry MIC1/MIC2 on input
// and the same mono signal on both sides on output.
#define AUDIO_SAMPLE_RATE 16000
#define AUDIO_CHANNELS    2

esp_err_t audio_init(void);

// Reads interleaved stereo frames (MIC1, MIC2). `bytes` must be a multiple of 4.
esp_err_t audio_read(int16_t *frames, size_t bytes);

// Plays mono 16 kHz samples; blocks until they are queued to I2S.
esp_err_t audio_play_mono(const int16_t *samples, size_t count);

// A short rising beep, used as the "I'm listening" cue.
void audio_beep(void);

void audio_set_volume(int volume_0_100);
