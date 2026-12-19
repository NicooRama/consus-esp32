#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BACKEND_OK = 0,
    BACKEND_NO_SPEECH,   // 422: Whisper heard nothing usable
    BACKEND_AUTH,        // 401/403: wrong API key
    BACKEND_NETWORK,     // could not connect / timed out
    BACKEND_ERROR,       // any other failure
} backend_result_t;

// Sends mono 16 kHz PCM as a WAV to POST /chat. On BACKEND_OK, *reply is a
// heap-allocated string the caller frees.
backend_result_t backend_chat_audio(const int16_t *pcm, size_t samples, char **reply);

// Receives mono 16 kHz PCM from POST /chat/tts, chunk by chunk, as it downloads.
// The callback returns false to stop early.
typedef bool (*backend_pcm_cb_t)(const int16_t *samples, size_t count, void *ctx);
backend_result_t backend_tts(const char *text, backend_pcm_cb_t cb, void *ctx);

const char *backend_result_text(backend_result_t r);
