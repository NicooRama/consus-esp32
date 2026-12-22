#pragma once

#include "cJSON.h"
#include "esp_err.h"

typedef enum {
    VOICE_IDLE = 0,    // waiting for the wake word
    VOICE_LISTENING,   // recording the request until silence
    VOICE_THINKING,    // waiting for consus-ai
    VOICE_SPEAKING,    // playing the spoken reply
} voice_state_t;

// UI hooks, called from the voice tasks.
typedef struct {
    void (*on_state)(voice_state_t state);
    void (*on_reply_begin)(void);           // a new answer starts streaming
    void (*on_phase)(const char *text);     // what the agent is doing
    void (*on_token)(const char *text);     // next piece of the answer (markdown)
    void (*on_blocks)(const cJSON *blocks); // cards to show with the answer
    void (*on_reply)(const char *text);   // the whole answer (markdown), once complete
    void (*on_error)(const char *message);
    void (*on_level)(int level_0_100);    // mic level while listening, for the UI meter
} voice_callbacks_t;

esp_err_t voice_init(const voice_callbacks_t *cb);

// Same as saying the wake word (the on-screen talk button).
void voice_start_listening(void);

// Interrupts listening or speaking and goes back to waiting for the wake word.
void voice_cancel(void);

// Wake-word threshold in hundredths (40-95). Applied by the audio task on its next frame.
void voice_set_wake_threshold(int threshold);
