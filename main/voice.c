#include "voice.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "backend.h"
#include "esp_afe_sr_models.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wn_models.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "model_path.h"
#include "net.h"
#include "settings.h"

static const char *TAG = "voice";

#define WAKE_WORD           "jarvis"
#define MIC_DIGITAL_GAIN    2       // ~+6 dB on top of the codec gain
#define MAX_RECORD_MS       12000
#define END_SILENCE_MS      800    // after speech, this much silence ends the request
#define SPEECH_MARGIN_DB    9.0f   // a frame is speech only if this much louder than the noise floor
#define BEEP_GUARD_MS       400    // ignore the first frames: our own beep and the end of "Jarvis"
#define SPEECH_START_MS     150    // this much continuous speech before the request counts as started
#define NO_SPEECH_GIVEUP_MS 6000   // nothing said after the wake word: give up
#define POST_SPEAK_DELAY_MS 300    // let the speaker's tail die out before listening again
#define MAX_RECORD_SAMPLES  (AUDIO_SAMPLE_RATE * MAX_RECORD_MS / 1000)

static voice_callbacks_t s_cb;
static const esp_afe_sr_iface_t *s_afe;
static esp_afe_sr_data_t *s_afe_data;
static TaskHandle_t s_worker;

static volatile voice_state_t s_state = VOICE_IDLE;
static volatile bool s_manual_start;
static volatile bool s_cancel;
static volatile int s_wake_thr_pending = -1;  // set from the UI, applied in the fetch loop

static int16_t *s_rec;
static size_t s_rec_len;
static int16_t *s_upload;          // the worker's own copy, so a new recording can't overwrite it
static volatile uint32_t s_req_id; // current request; bumped to abandon the one in flight
static volatile uint32_t s_pending_id; // id of the recording handed to the worker

static void apply_wake_threshold(int threshold)
{
    if (s_afe->set_wakenet_threshold(s_afe_data, 1, threshold / 100.0f) != 1) {
        ESP_LOGW(TAG, "could not set wake threshold %d", threshold);
    } else {
        ESP_LOGI(TAG, "wake threshold %.2f", threshold / 100.0f);
    }
}

void voice_set_wake_threshold(int threshold)
{
    s_wake_thr_pending = threshold;
}

static void set_state(voice_state_t state)
{
    if (state == VOICE_IDLE) {
        s_cancel = false;
        s_afe->enable_wakenet(s_afe_data);
    } else {
        s_afe->disable_wakenet(s_afe_data);
    }
    s_state = state;
    if (s_cb.on_state) {
        s_cb.on_state(state);
    }
}

static void report_error(const char *msg)
{
    ESP_LOGW(TAG, "%s", msg);
    if (s_cb.on_error) {
        s_cb.on_error(msg);
    }
}

#define VOICE_DEBUG_DUMP 0
#if VOICE_DEBUG_DUMP
// ---- Debug: when a loud sound is heard, dump 3 s of raw stereo mic audio to the console as hex.
#define DUMP_SAMPLES (AUDIO_SAMPLE_RATE * 3)
static int16_t *s_ring;          // stereo ring, DUMP_SAMPLES frames
static size_t s_ring_pos;
static int16_t *s_dump;
static TaskHandle_t s_dump_task;

static void dump_task(void *arg)
{
    static char line[2 * 256 * 4 + 1];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        printf("\nDUMP_BEGIN %d\n", DUMP_SAMPLES);
        for (int i = 0; i < DUMP_SAMPLES * 2; i += 256) {
            char *p = line;
            for (int j = 0; j < 256 && i + j < DUMP_SAMPLES * 2; j++) {
                p += sprintf(p, "%04x", (uint16_t)s_dump[i + j]);
            }
            printf("D:%s\n", line);
            if ((i / 256) % 16 == 0) {
                vTaskDelay(1);
            }
        }
        printf("DUMP_END\n");
        fflush(stdout);
    }
}

static void ring_push(const int16_t *buf, int frames, int channels, int64_t *trigger_at)
{
    int pk = 0;
    for (int i = 0; i < frames; i++) {
        s_ring[s_ring_pos * 2] = buf[i * channels];
        s_ring[s_ring_pos * 2 + 1] = buf[i * channels + 1];
        s_ring_pos = (s_ring_pos + 1) % DUMP_SAMPLES;
        if (abs(buf[i * channels]) > pk) {
            pk = abs(buf[i * channels]);
        }
    }
    int64_t now = esp_timer_get_time();
    static int64_t cooldown_until;
    if (*trigger_at == 0 && pk > 3000 && now > cooldown_until) {
        *trigger_at = now + 2300000;  // keep ~0.7 s before the onset
    }
    if (*trigger_at && now >= *trigger_at) {
        *trigger_at = 0;
        cooldown_until = now + 8000000;
        for (size_t k = 0; k < DUMP_SAMPLES; k++) {
            size_t src = (s_ring_pos + k) % DUMP_SAMPLES;
            s_dump[k * 2] = s_ring[src * 2];
            s_dump[k * 2 + 1] = s_ring[src * 2 + 1];
        }
        xTaskNotifyGive(s_dump_task);
    }
}

#endif

static void feed_task(void *arg)
{
#if VOICE_DEBUG_DUMP
    int64_t trigger_at = 0;
    s_ring = heap_caps_calloc(DUMP_SAMPLES * 2, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    s_dump = heap_caps_calloc(DUMP_SAMPLES * 2, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    xTaskCreatePinnedToCoreWithCaps(dump_task, "dump", 4096, NULL, 1, &s_dump_task, 0, MALLOC_CAP_SPIRAM);
#endif

    const int chunk = s_afe->get_feed_chunksize(s_afe_data);
    const int channels = s_afe->get_feed_channel_num(s_afe_data);
    const size_t bytes = chunk * channels * sizeof(int16_t);
    int16_t *buf = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    assert(buf);
    ESP_LOGI(TAG, "feeding AFE: %d samples x %d ch", chunk, channels);

    // Diagnostics: per-channel level every 30 s.
    double sum[2] = {0};
    int peak[2] = {0};
    int frames = 0;
    int64_t last_us = esp_timer_get_time();
    for (;;) {
        if (audio_read(buf, bytes) == ESP_OK) {
#if VOICE_DEBUG_DUMP
            ring_push(buf, chunk, channels, &trigger_at);
#endif
            for (int i = 0; i < chunk; i++) {
                for (int c = 0; c < 2 && c < channels; c++) {
                    // The board's mics are quiet even at max PGA gain: add digital gain.
                    int v = buf[i * channels + c] * MIC_DIGITAL_GAIN;
                    v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
                    buf[i * channels + c] = (int16_t)v;
                    sum[c] += (double)v * v;
                    if (abs(v) > peak[c]) {
                        peak[c] = abs(v);
                    }
                }
            }
            frames += chunk;
            s_afe->feed(s_afe_data, buf);
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        int64_t now = esp_timer_get_time();
        if (now - last_us >= 30000000 && frames > 0) {
            ESP_LOGI(TAG, "mic: ch0 %.1f dBFS pk %d | ch1 %.1f dBFS pk %d | %d samples/s",
                     10 * log10(sum[0] / frames / 1073741824.0 + 1e-12), peak[0],
                     10 * log10(sum[1] / frames / 1073741824.0 + 1e-12), peak[1],
                     (int)(frames * 1000000LL / (now - last_us)));
            sum[0] = sum[1] = 0;
            peak[0] = peak[1] = 0;
            frames = 0;
            last_us = now;
        }
    }
}

static int level_of(const int16_t *pcm, int n)
{
    if (n <= 0) {
        return 0;
    }
    double sum = 0;
    for (int i = 0; i < n; i++) {
        sum += (double)pcm[i] * pcm[i];
    }
    // Map -60..-10 dBFS to 0..100.
    double db = 10.0 * log10(sum / n / (32768.0 * 32768.0) + 1e-12);
    int level = (int)((db + 60.0) * 2.0);
    return level < 0 ? 0 : level > 100 ? 100 : level;
}

static void fetch_task(void *arg)
{
    bool speech_seen = false;
    int speech_run_ms = 0;
    int silence_ms = 0;
    int listen_ms = 0;
    int64_t last_level_us = 0;
    // Background noise level (dBFS), tracked while idle: falls fast, rises slowly, so a
    // spoken wake word barely moves it but a fan or TV switched on is learned in a few seconds.
    float noise_db = 0;
    bool noise_init = false;
    float speech_db = -40.0f;

    for (;;) {
        afe_fetch_result_t *res = s_afe->fetch(s_afe_data);
        if (!res || res->ret_value == ESP_FAIL) {
            continue;
        }
        if (s_wake_thr_pending >= 0) {
            apply_wake_threshold(s_wake_thr_pending);
            s_wake_thr_pending = -1;
        }
        const int samples = res->data_size / sizeof(int16_t);
        const int frame_ms = samples * 1000 / AUDIO_SAMPLE_RATE;

        if (res->wakeup_state != WAKENET_NO_DETECT) {
            ESP_LOGI(TAG, "wakenet state %d (model %d, word %d)", res->wakeup_state,
                     res->wakenet_model_index, res->wake_word_index);
        }
        static int fetches;
        static int64_t fetch_t0;
        fetches++;
        if (esp_timer_get_time() - fetch_t0 >= 30000000) {
            ESP_LOGI(TAG, "fetch: %d frames/30s, %d samples each, vad %d, vol %.1f dB", fetches, samples,
                     res->vad_state, res->data_volume);
            fetches = 0;
            fetch_t0 = esp_timer_get_time();
        }

        if (s_state == VOICE_IDLE) {
            float vol = res->data_volume;
            if (!noise_init) {
                noise_db = vol;
                noise_init = true;
            } else if (vol < noise_db) {
                noise_db += 0.2f * (vol - noise_db);
            } else {
                noise_db += 0.005f * (vol - noise_db);
            }
        }

        if (s_state == VOICE_IDLE) {
            bool woke = res->wakeup_state == WAKENET_DETECTED;
            if (!woke && !s_manual_start) {
                continue;
            }
            s_manual_start = false;
            if (woke) {
                ESP_LOGI(TAG, "wake word detected");
            }
            if (!net_is_connected()) {
                report_error("Sin WiFi: configurala desde el ícono de arriba.");
                continue;
            }
            s_rec_len = 0;
            speech_seen = false;
            speech_run_ms = 0;
            silence_ms = 0;
            listen_ms = 0;
            speech_db = noise_db + SPEECH_MARGIN_DB;
            ESP_LOGI(TAG, "noise floor %.1f dBFS, speech above %.1f dBFS", noise_db, speech_db);
            set_state(VOICE_LISTENING);
            audio_beep();
            continue;
        }

        if (s_state != VOICE_LISTENING) {
            continue;  // thinking or speaking: the mic is ignored
        }

        if (s_cancel) {
            set_state(VOICE_IDLE);
            continue;
        }

        size_t room = MAX_RECORD_SAMPLES - s_rec_len;
        size_t n = (size_t)samples < room ? (size_t)samples : room;
        memcpy(s_rec + s_rec_len, res->data, n * sizeof(int16_t));
        s_rec_len += n;
        listen_ms += frame_ms;

        // WebRTC VAD alone calls most steady background noise "speech", so also require
        // the frame to stand out from the noise floor measured before the wake word.
        bool speech = listen_ms > BEEP_GUARD_MS && res->vad_state == VAD_SPEECH && res->data_volume > speech_db;
        // A short blip (echo, a click) must not count as the request having started, or the
        // pause people make after the beep would end the recording before they speak.
        speech_run_ms = speech ? speech_run_ms + frame_ms : 0;
        if (speech_run_ms >= SPEECH_START_MS) {
            speech_seen = true;
        }
        if (speech) {
            silence_ms = 0;
        } else if (speech_seen) {
            silence_ms += frame_ms;
        }

        int64_t now = esp_timer_get_time();
        if (s_cb.on_level && now - last_level_us > 80000) {
            last_level_us = now;
            s_cb.on_level(level_of(res->data, samples));
        }

        if (!speech_seen && listen_ms >= NO_SPEECH_GIVEUP_MS) {
            report_error("No te escuché. Decí «Jarvis» y probá de nuevo.");
            set_state(VOICE_IDLE);
        } else if ((speech_seen && silence_ms >= END_SILENCE_MS) || s_rec_len >= MAX_RECORD_SAMPLES) {
            ESP_LOGI(TAG, "request recorded: %u ms", (unsigned)(s_rec_len * 1000 / AUDIO_SAMPLE_RATE));
            s_pending_id = ++s_req_id;
            set_state(VOICE_THINKING);
            xTaskNotifyGive(s_worker);
        }
    }
}

// ---- Playback: the download writes into a PSRAM jitter buffer and a separate task plays it,
// so WiFi hiccups don't reach the speaker as gaps.
#define PLAY_BUF_MS     8000   // buffer capacity
#define PLAY_PREBUF_MS  700    // audio buffered before (re)starting playback
#define PLAY_BUF_BYTES  (AUDIO_SAMPLE_RATE * PLAY_BUF_MS / 1000 * sizeof(int16_t))
#define PLAY_PREBUF_BYTES (AUDIO_SAMPLE_RATE * PLAY_PREBUF_MS / 1000 * sizeof(int16_t))

static StreamBufferHandle_t s_play_sb;
static TaskHandle_t s_player;
static SemaphoreHandle_t s_play_done;
static volatile bool s_download_done;

static bool play_chunk(const int16_t *samples, size_t count, void *ctx)
{
    const uint8_t *p = (const uint8_t *)samples;
    size_t left = count * sizeof(int16_t);
    while (left > 0) {
        if (s_cancel) {
            return false;
        }
        size_t n = xStreamBufferSend(s_play_sb, p, left, pdMS_TO_TICKS(100));
        p += n;
        left -= n;
    }
    return true;
}

static void player_task(void *arg)
{
    static int16_t pcm[512];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        bool buffering = true;
        int underruns = 0;
        size_t played = 0;
        while (!s_cancel) {
            size_t avail = xStreamBufferBytesAvailable(s_play_sb);
            if (buffering) {
                if (avail >= PLAY_PREBUF_BYTES || s_download_done) {
                    buffering = false;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    continue;
                }
            }
            size_t n = xStreamBufferReceive(s_play_sb, pcm, sizeof(pcm), pdMS_TO_TICKS(20));
            if (n & 1) {
                // A partial send can split a sample: wait for its other byte.
                n += xStreamBufferReceive(s_play_sb, (uint8_t *)pcm + n, 1, pdMS_TO_TICKS(500));
                n &= ~(size_t)1;
            }
            if (n >= sizeof(int16_t)) {
                audio_play_mono(pcm, n / sizeof(int16_t));
                played += n / sizeof(int16_t);
            } else if (s_download_done && xStreamBufferIsEmpty(s_play_sb)) {
                break;
            } else {
                underruns++;
                buffering = true;
            }
        }
        ESP_LOGI(TAG, "played %u ms, %d underruns", (unsigned)(played * 1000 / AUDIO_SAMPLE_RATE), underruns);
        xSemaphoreGive(s_play_done);
    }
}

// Streaming callbacks: ignored once the request was cancelled (ctx is its id).
static bool still_current(void *ctx)
{
    return (uint32_t)(uintptr_t)ctx == s_req_id;
}

static void stream_phase(const char *text, void *ctx)
{
    if (still_current(ctx) && s_cb.on_phase) {
        s_cb.on_phase(text);
    }
}

static void stream_token(const char *text, void *ctx)
{
    if (still_current(ctx) && s_cb.on_token) {
        s_cb.on_token(text);
    }
}

static void stream_blocks(const cJSON *blocks, void *ctx)
{
    if (still_current(ctx) && s_cb.on_blocks) {
        s_cb.on_blocks(blocks);
    }
}

static void worker_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        const uint32_t id = s_pending_id;
        if (id != s_req_id) {
            continue;  // cancelled before we got to it
        }
        const size_t len = s_rec_len;
        memcpy(s_upload, s_rec, len * sizeof(int16_t));

        char *reply = NULL;
        int64_t t0 = esp_timer_get_time();
        if (s_cb.on_reply_begin) {
            s_cb.on_reply_begin();
        }
        const backend_stream_cb_t stream_cb = {
            .on_phase = stream_phase,
            .on_token = stream_token,
            .on_blocks = stream_blocks,
            .ctx = (void *)(uintptr_t)id,
        };
        backend_result_t r = backend_chat_stream(s_upload, len, &stream_cb, &reply);
        ESP_LOGI(TAG, "chat took %lld ms", (esp_timer_get_time() - t0) / 1000);

        if (id != s_req_id) {
            // Cancelled while thinking: the UI already went back to idle (and may be on a new request).
            ESP_LOGI(TAG, "reply discarded: request was cancelled");
            free(reply);
            continue;
        }
        if (r != BACKEND_OK) {
            report_error(backend_result_text(r));
            set_state(VOICE_IDLE);
            continue;
        }
        if (s_cb.on_reply) {
            s_cb.on_reply(reply);
        }

        if (!s_cancel) {
            set_state(VOICE_SPEAKING);
            t0 = esp_timer_get_time();
            xStreamBufferReset(s_play_sb);
            s_download_done = false;
            xTaskNotifyGive(s_player);
            r = backend_tts(reply, play_chunk, NULL);
            s_download_done = true;
            ESP_LOGI(TAG, "tts downloaded in %lld ms", (esp_timer_get_time() - t0) / 1000);
            xSemaphoreTake(s_play_done, portMAX_DELAY);
            ESP_LOGI(TAG, "tts finished in %lld ms", (esp_timer_get_time() - t0) / 1000);
            if (r != BACKEND_OK && r != BACKEND_NETWORK) {
                ESP_LOGW(TAG, "tts failed: %s", backend_result_text(r));
            }
            vTaskDelay(pdMS_TO_TICKS(POST_SPEAK_DELAY_MS));
        }
        free(reply);
        // Drop whatever the mic picked up of our own voice before re-arming the wake word.
        s_afe->reset_buffer(s_afe_data);
        set_state(VOICE_IDLE);
    }
}

esp_err_t voice_init(const voice_callbacks_t *cb)
{
    s_cb = *cb;

    s_rec = heap_caps_malloc(MAX_RECORD_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    s_upload = heap_caps_malloc(MAX_RECORD_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    ESP_RETURN_ON_FALSE(s_rec && s_upload, ESP_ERR_NO_MEM, TAG, "no PSRAM for the recording buffer");

    srmodel_list_t *models = esp_srmodel_init("model");
    ESP_RETURN_ON_FALSE(models, ESP_FAIL, TAG, "no speech models in the 'model' partition");
    char *wn_name = esp_srmodel_filter(models, ESP_WN_PREFIX, WAKE_WORD);
    ESP_RETURN_ON_FALSE(wn_name, ESP_FAIL, TAG, "wake word model '%s' not flashed", WAKE_WORD);

    // "MN": channel 0 is MIC1, channel 1 (MIC2) is ignored. No playback reference is
    // wired back to the ADC, so AEC stays off and the mic is muted while speaking.
    afe_config_t *cfg = afe_config_init("MN", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    ESP_RETURN_ON_FALSE(cfg, ESP_FAIL, TAG, "afe_config_init failed");
    cfg->aec_init = false;
    cfg->wakenet_init = true;
    cfg->wakenet_model_name = wn_name;
    cfg->wakenet_mode = DET_MODE_95;  // aggressive: fewer missed wake words
    cfg->vad_init = true;
    cfg->vad_mode = VAD_MODE_3;
    cfg->vad_min_noise_ms = 300;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg->afe_perferred_core = 1;

    s_afe = esp_afe_handle_from_config(cfg);
    s_afe_data = s_afe->create_from_config(cfg);
    afe_config_free(cfg);
    ESP_RETURN_ON_FALSE(s_afe_data, ESP_FAIL, TAG, "AFE create failed");
    s_afe->print_pipeline(s_afe_data);
    // Low values let non-native pronunciations ("yarvis") trigger; high values cut false wakes.
    // Tuned from the volume popup and stored in NVS.
    apply_wake_threshold(settings_get_wake_threshold());
    ESP_LOGI(TAG, "wake word model: %s", wn_name);

    s_play_sb = xStreamBufferCreateWithCaps(PLAY_BUF_BYTES, sizeof(int16_t), MALLOC_CAP_SPIRAM);
    s_play_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_play_sb && s_play_done, ESP_ERR_NO_MEM, TAG, "playback buffer");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(player_task, "player", 4096, NULL, 6, &s_player, 0,
                                                        MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "player task");

    // Internal RAM is nearly all taken by WiFi, LVGL and the LCD driver: stacks go to PSRAM.
    // The worker must exist before fetch_task can notify it.
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(worker_task, "voice_net", 8192, NULL, 4, &s_worker, 0,
                                                        MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "voice_net task");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(fetch_task, "afe_fetch", 8192, NULL, 5, NULL, 1,
                                                        MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "afe_fetch task");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCoreWithCaps(feed_task, "afe_feed", 4096, NULL, 5, NULL, 0,
                                                        MALLOC_CAP_SPIRAM) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "afe_feed task");

    set_state(VOICE_IDLE);
    return ESP_OK;
}

void voice_start_listening(void)
{
    if (s_state == VOICE_IDLE) {
        s_manual_start = true;
    }
}

void voice_cancel(void)
{
    if (s_state == VOICE_THINKING) {
        // The worker is blocked on HTTP and can't be interrupted: abandon its request instead.
        // It drops the reply when it arrives; meanwhile the panel is free for a new one.
        s_req_id++;
        s_afe->reset_buffer(s_afe_data);
        set_state(VOICE_IDLE);
    } else if (s_state != VOICE_IDLE) {
        s_cancel = true;
    }
}
