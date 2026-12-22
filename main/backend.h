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

// Same upload to POST /chat/stream, reading the server-sent events as they arrive:
// "phase" (what the agent is doing), "token" (answer text), "ui_blocks" (cards to show),
// "error", "done". Callbacks run on the calling task; any may be NULL. On BACKEND_OK,
// *reply is the whole answer text (heap, caller frees).
typedef struct cJSON cJSON;
typedef struct {
    void (*on_phase)(const char *text, void *ctx);
    void (*on_token)(const char *text, void *ctx);
    void (*on_blocks)(const cJSON *blocks, void *ctx);  // array; valid only during the call
    void *ctx;
} backend_stream_cb_t;
backend_result_t backend_chat_stream(const int16_t *pcm, size_t samples, const backend_stream_cb_t *cb,
                                     char **reply);

// Raw RGB565A8 thumbnail of an image URL (GET /chat/thumb), size*size*3 bytes into out.
backend_result_t backend_thumb(const char *url, int size, uint8_t *out, size_t out_len);

// Receives mono 16 kHz PCM from POST /chat/tts, chunk by chunk, as it downloads.
// The callback returns false to stop early.
typedef bool (*backend_pcm_cb_t)(const int16_t *samples, size_t count, void *ctx);
backend_result_t backend_tts(const char *text, backend_pcm_cb_t cb, void *ctx);

// GET /health. consus-ai answers {"status": "ok"|"degraded", "checks": {...}} (checks only with
// a valid key). No connection, a timeout or a non-200 counts as down. `detail` gets a short
// reason when not healthy ("" when healthy).
typedef enum {
    BACKEND_HEALTH_UNKNOWN = 0,  // not checked yet
    BACKEND_HEALTH_OK,
    BACKEND_HEALTH_DEGRADED,
    BACKEND_HEALTH_DOWN,
} backend_health_t;
backend_health_t backend_health(char *detail, size_t detail_len);

const char *backend_result_text(backend_result_t r);
