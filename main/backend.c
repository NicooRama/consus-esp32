#include "backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "secrets.h"
#include "settings.h"

static const char *TAG = "backend";

#define CHAT_TIMEOUT_MS  90000  // the agent may chain several tool calls
#define TTS_TIMEOUT_MS   30000
#define MAX_REPLY_BYTES  (32 * 1024)
#define BOUNDARY         "----consuspanel7d1f2a"

static esp_http_client_handle_t open_post(const char *path, const char *content_type, int timeout_ms)
{
    char url[160];
    snprintf(url, sizeof(url), "%s%s", SECRET_BACKEND_URL, path);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = timeout_ms,
        .buffer_size = 4096,
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client) {
        esp_http_client_set_header(client, "X-API-Key", SECRET_API_KEY);
        esp_http_client_set_header(client, "Content-Type", content_type);
    }
    return client;
}

static bool write_all(esp_http_client_handle_t client, const void *data, size_t len)
{
    const char *p = data;
    while (len > 0) {
        int n = esp_http_client_write(client, p, len);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static int read_full(esp_http_client_handle_t client, void *buf, int len)
{
    int got = 0;
    while (got < len) {
        int n = esp_http_client_read(client, (char *)buf + got, len - got);
        if (n <= 0) {
            break;
        }
        got += n;
    }
    return got;
}

static backend_result_t status_to_result(int status)
{
    if (status == 200) {
        return BACKEND_OK;
    }
    if (status == 422) {
        return BACKEND_NO_SPEECH;
    }
    if (status == 401 || status == 403) {
        return BACKEND_AUTH;
    }
    return BACKEND_ERROR;
}

static void wav_header(uint8_t h[44], uint32_t data_bytes)
{
    const uint32_t rate = AUDIO_SAMPLE_RATE, byte_rate = rate * 2, riff = 36 + data_bytes;
    memcpy(h, "RIFF", 4);
    memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    const uint32_t fmt_len = 16;
    const uint16_t pcm = 1, channels = 1, block = 2, bits = 16;
    memcpy(h + 16, &fmt_len, 4);
    memcpy(h + 20, &pcm, 2);
    memcpy(h + 22, &channels, 2);
    memcpy(h + 24, &rate, 4);
    memcpy(h + 28, &byte_rate, 4);
    memcpy(h + 32, &block, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data_bytes, 4);
}

backend_result_t backend_chat_audio(const int16_t *pcm, size_t samples, char **reply)
{
    *reply = NULL;
    const uint32_t pcm_bytes = samples * sizeof(int16_t);

    char head[384];
    int head_len = snprintf(head, sizeof(head),
                            "--" BOUNDARY "\r\n"
                            "Content-Disposition: form-data; name=\"session_id\"\r\n\r\n"
                            "%s\r\n"
                            "--" BOUNDARY "\r\n"
                            "Content-Disposition: form-data; name=\"audio\"; filename=\"panel.wav\"\r\n"
                            "Content-Type: audio/wav\r\n\r\n",
                            settings_session_id());
    static const char tail[] = "\r\n--" BOUNDARY "--\r\n";
    uint8_t wav[44];
    wav_header(wav, pcm_bytes);
    const int total = head_len + sizeof(wav) + pcm_bytes + (sizeof(tail) - 1);

    esp_http_client_handle_t client = open_post("/chat", "multipart/form-data; boundary=" BOUNDARY, CHAT_TIMEOUT_MS);
    if (!client) {
        return BACKEND_ERROR;
    }

    backend_result_t result = BACKEND_NETWORK;
    if (esp_http_client_open(client, total) != ESP_OK) {
        ESP_LOGE(TAG, "chat: could not connect");
        goto done;
    }
    if (!write_all(client, head, head_len) || !write_all(client, wav, sizeof(wav)) ||
        !write_all(client, pcm, pcm_bytes) || !write_all(client, tail, sizeof(tail) - 1)) {
        ESP_LOGE(TAG, "chat: upload failed");
        goto done;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    result = status_to_result(status);
    ESP_LOGI(TAG, "chat: HTTP %d (%u bytes of audio sent)", status, (unsigned)pcm_bytes);

    char *body = heap_caps_calloc(1, MAX_REPLY_BYTES + 1, MALLOC_CAP_SPIRAM);
    if (!body) {
        result = BACKEND_ERROR;
        goto done;
    }
    int len = read_full(client, body, MAX_REPLY_BYTES);
    if (result == BACKEND_OK) {
        cJSON *json = cJSON_ParseWithLength(body, len);
        const cJSON *resp = cJSON_GetObjectItemCaseSensitive(json, "response");
        if (cJSON_IsString(resp) && resp->valuestring) {
            *reply = strdup(resp->valuestring);
        } else {
            ESP_LOGE(TAG, "chat: unexpected body: %.200s", body);
            result = BACKEND_ERROR;
        }
        cJSON_Delete(json);
    } else {
        ESP_LOGW(TAG, "chat: %.200s", body);
    }
    free(body);

done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

backend_result_t backend_tts(const char *text, backend_pcm_cb_t cb, void *ctx)
{
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "text", text);
    cJSON_AddNumberToObject(req, "sample_rate", AUDIO_SAMPLE_RATE);
    char *payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (!payload) {
        return BACKEND_ERROR;
    }

    esp_http_client_handle_t client = open_post("/chat/tts", "application/json", TTS_TIMEOUT_MS);
    if (!client) {
        free(payload);
        return BACKEND_ERROR;
    }

    backend_result_t result = BACKEND_NETWORK;
    const int payload_len = strlen(payload);
    if (esp_http_client_open(client, payload_len) != ESP_OK || !write_all(client, payload, payload_len)) {
        ESP_LOGE(TAG, "tts: request failed");
        goto done;
    }
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    result = status_to_result(status);
    if (result != BACKEND_OK) {
        ESP_LOGW(TAG, "tts: HTTP %d", status);
        goto done;
    }

    // Walk the RIFF chunks up to "data" instead of assuming a 44-byte header.
    uint8_t hdr[12];
    if (read_full(client, hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        ESP_LOGE(TAG, "tts: not a WAV");
        result = BACKEND_ERROR;
        goto done;
    }
    for (;;) {
        uint8_t ch[8];
        if (read_full(client, ch, 8) != 8) {
            result = BACKEND_ERROR;
            goto done;
        }
        uint32_t size;
        memcpy(&size, ch + 4, 4);
        if (!memcmp(ch, "data", 4)) {
            break;
        }
        if (!memcmp(ch, "fmt ", 4)) {
            uint8_t fmt[16];
            if (size < 16 || read_full(client, fmt, 16) != 16) {
                result = BACKEND_ERROR;
                goto done;
            }
            uint16_t channels;
            uint32_t rate;
            memcpy(&channels, fmt + 2, 2);
            memcpy(&rate, fmt + 4, 4);
            if (channels != 1 || rate != AUDIO_SAMPLE_RATE) {
                ESP_LOGE(TAG, "tts: unsupported format %u ch @ %u Hz", channels, (unsigned)rate);
                result = BACKEND_ERROR;
                goto done;
            }
            size -= 16;
        }
        uint8_t skip[64];
        while (size > 0) {
            int n = read_full(client, skip, size < sizeof(skip) ? size : sizeof(skip));
            if (n <= 0) {
                result = BACKEND_ERROR;
                goto done;
            }
            size -= n;
        }
    }

    static int16_t pcm[1024];
    for (;;) {
        int n = esp_http_client_read(client, (char *)pcm, sizeof(pcm));
        if (n <= 0) {
            break;
        }
        if (n & 1) {
            // Keep samples aligned: fetch the missing half of the last sample.
            if (read_full(client, (char *)pcm + n, 1) == 1) {
                n++;
            } else {
                n--;
            }
        }
        if (n > 0 && !cb(pcm, n / 2, ctx)) {
            break;
        }
    }

done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    free(payload);
    return result;
}

const char *backend_result_text(backend_result_t r)
{
    switch (r) {
    case BACKEND_OK:
        return "OK";
    case BACKEND_NO_SPEECH:
        return "No te escuché bien. Probá de nuevo.";
    case BACKEND_AUTH:
        return "El backend rechazó la API key.";
    case BACKEND_NETWORK:
        return "No pude conectarme con consus-ai.";
    default:
        return "Algo falló en consus-ai.";
    }
}
