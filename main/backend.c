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

// Opens POST `path` and uploads the recording as multipart (session_id + audio WAV).
// Returns the client with headers fetched, or NULL (and *result set) on failure.
static esp_http_client_handle_t upload_audio(const char *path, const int16_t *pcm, size_t samples,
                                             backend_result_t *result)
{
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

    *result = BACKEND_ERROR;
    esp_http_client_handle_t client = open_post(path, "multipart/form-data; boundary=" BOUNDARY, CHAT_TIMEOUT_MS);
    if (!client) {
        return NULL;
    }
    *result = BACKEND_NETWORK;
    if (esp_http_client_open(client, total) != ESP_OK) {
        ESP_LOGE(TAG, "%s: could not connect", path);
        goto fail;
    }
    if (!write_all(client, head, head_len) || !write_all(client, wav, sizeof(wav)) ||
        !write_all(client, pcm, pcm_bytes) || !write_all(client, tail, sizeof(tail) - 1)) {
        ESP_LOGE(TAG, "%s: upload failed", path);
        goto fail;
    }
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    *result = status_to_result(status);
    ESP_LOGI(TAG, "%s: HTTP %d (%u bytes of audio sent)", path, status, (unsigned)pcm_bytes);
    if (*result != BACKEND_OK) {
        char body[200] = "";
        int n = read_full(client, body, sizeof(body) - 1);
        body[n > 0 ? n : 0] = '\0';
        ESP_LOGW(TAG, "%s: %s", path, body);
        goto fail;
    }
    return client;

fail:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return NULL;
}

backend_result_t backend_chat_audio(const int16_t *pcm, size_t samples, char **reply)
{
    *reply = NULL;
    backend_result_t result;
    esp_http_client_handle_t client = upload_audio("/chat", pcm, samples, &result);
    if (!client) {
        return result;
    }
    char *body = heap_caps_calloc(1, MAX_REPLY_BYTES + 1, MALLOC_CAP_SPIRAM);
    if (!body) {
        result = BACKEND_ERROR;
        goto done;
    }
    int len = read_full(client, body, MAX_REPLY_BYTES);
    cJSON *json = cJSON_ParseWithLength(body, len);
    const cJSON *resp = cJSON_GetObjectItemCaseSensitive(json, "response");
    if (cJSON_IsString(resp) && resp->valuestring) {
        *reply = strdup(resp->valuestring);
    } else {
        ESP_LOGE(TAG, "chat: unexpected body: %.200s", body);
        result = BACKEND_ERROR;
    }
    cJSON_Delete(json);
    free(body);

done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

/* ---- Server-sent events ---------------------------------------------------------------- */

#define SSE_LINE_MAX  (64 * 1024)  // a ui_blocks frame with many cards is one long line
#define SSE_READ      64           // small reads: esp_http_client_read waits to fill the buffer

typedef struct {
    const backend_stream_cb_t *cb;
    char event[24];
    char *reply;
    size_t reply_len, reply_cap;
    bool done;
    bool failed;
} sse_state_t;

static void reply_append(sse_state_t *st, const char *text)
{
    size_t n = strlen(text);
    if (st->reply_len + n + 1 > st->reply_cap) {
        size_t cap = (st->reply_len + n + 1) * 2;
        char *r = heap_caps_realloc(st->reply, cap, MALLOC_CAP_SPIRAM);
        if (!r) {
            return;
        }
        st->reply = r;
        st->reply_cap = cap;
    }
    memcpy(st->reply + st->reply_len, text, n + 1);
    st->reply_len += n;
}

static void sse_dispatch(sse_state_t *st, const char *data)
{
    cJSON *json = cJSON_Parse(data);
    const backend_stream_cb_t *cb = st->cb;
    const cJSON *text = cJSON_GetObjectItem(json, "text");
    const char *t = cJSON_IsString(text) ? text->valuestring : NULL;

    if (!strcmp(st->event, "token") && t) {
        reply_append(st, t);
        if (cb->on_token) {
            cb->on_token(t, cb->ctx);
        }
    } else if (!strcmp(st->event, "phase") && t) {
        if (cb->on_phase) {
            cb->on_phase(t, cb->ctx);
        }
    } else if (!strcmp(st->event, "ui_blocks")) {
        const cJSON *blocks = cJSON_GetObjectItem(json, "blocks");
        if (cJSON_IsArray(blocks) && cb->on_blocks) {
            cb->on_blocks(blocks, cb->ctx);
        }
    } else if (!strcmp(st->event, "error")) {
        ESP_LOGW(TAG, "stream error: %s", t ? t : data);
        if (t && st->reply_len == 0) {
            reply_append(st, t);  // the server's message is still worth showing and saying
            if (cb->on_token) {
                cb->on_token(t, cb->ctx);
            }
        }
        st->failed = st->reply_len == 0;
    } else if (!strcmp(st->event, "done")) {
        st->done = true;
    }
    cJSON_Delete(json);
}

backend_result_t backend_chat_stream(const int16_t *pcm, size_t samples, const backend_stream_cb_t *cb,
                                     char **reply)
{
    *reply = NULL;
    backend_result_t result;
    esp_http_client_handle_t client = upload_audio("/chat/stream", pcm, samples, &result);
    if (!client) {
        return result;
    }

    sse_state_t st = {.cb = cb};
    char *line = heap_caps_malloc(SSE_LINE_MAX, MALLOC_CAP_SPIRAM);
    char *data = heap_caps_malloc(SSE_LINE_MAX, MALLOC_CAP_SPIRAM);
    if (!line || !data) {
        result = BACKEND_ERROR;
        goto out;
    }
    size_t line_len = 0, data_len = 0;
    bool overflow = false;
    char buf[SSE_READ];
    while (!st.done) {
        int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\r') {
                continue;
            }
            if (c != '\n') {
                if (line_len < SSE_LINE_MAX - 1) {
                    line[line_len++] = c;
                } else {
                    overflow = true;
                }
                continue;
            }
            line[line_len] = '\0';
            if (line_len == 0) {
                // Blank line: end of one event.
                if (data_len && !overflow) {
                    data[data_len] = '\0';
                    sse_dispatch(&st, data);
                } else if (overflow) {
                    ESP_LOGW(TAG, "dropped an oversized '%s' event", st.event);
                }
                data_len = 0;
                st.event[0] = '\0';
                overflow = false;
            } else if (!strncmp(line, "event:", 6)) {
                snprintf(st.event, sizeof(st.event), "%s", line + 6 + (line[6] == ' '));
            } else if (!strncmp(line, "data:", 5)) {
                const char *d = line + 5 + (line[5] == ' ');
                size_t dl = strlen(d);
                if (data_len + dl + 1 < SSE_LINE_MAX) {
                    if (data_len) {
                        data[data_len++] = '\n';
                    }
                    memcpy(data + data_len, d, dl);
                    data_len += dl;
                } else {
                    overflow = true;
                }
            }
            line_len = 0;
        }
    }

    if (st.reply_len > 0) {
        *reply = st.reply;
        st.reply = NULL;
        result = BACKEND_OK;
    } else {
        result = st.failed || st.done ? BACKEND_ERROR : BACKEND_NETWORK;
    }

out:
    free(st.reply);
    free(line);
    free(data);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

/* ---- Thumbnails ------------------------------------------------------------------------ */

static void url_encode(const char *in, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in && o + 4 < size; in++) {
        unsigned char c = *in;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-_.~", c)) {
            out[o++] = c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    out[o] = '\0';
}

backend_result_t backend_thumb(const char *url, int size, uint8_t *out, size_t out_len)
{
    const size_t want = (size_t)size * size * 3;
    if (out_len < want) {
        return BACKEND_ERROR;
    }
    char *enc = malloc(1024);
    char *full = malloc(1280);
    if (!enc || !full) {
        free(enc);
        free(full);
        return BACKEND_ERROR;
    }
    url_encode(url, enc, 1024);
    snprintf(full, 1280, "%s/chat/thumb?size=%d&url=%s", SECRET_BACKEND_URL, size, enc);
    free(enc);

    esp_http_client_config_t cfg = {
        .url = full,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 15000,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    backend_result_t result = BACKEND_NETWORK;
    if (!client) {
        free(full);
        return BACKEND_ERROR;
    }
    esp_http_client_set_header(client, "X-API-Key", SECRET_API_KEY);
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);
        result = status_to_result(status);
        if (result == BACKEND_OK && read_full(client, out, want) != (int)want) {
            result = BACKEND_ERROR;
        }
        if (status != 200) {
            ESP_LOGW(TAG, "thumb: HTTP %d for %s", status, url);
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    free(full);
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

/* ---- Health ---------------------------------------------------------------------------- */

#define HEALTH_TIMEOUT_MS 10000  // /health pings every MCP server, give it a moment
#define HEALTH_MAX_BYTES  2048

static void detail_add(char *detail, size_t len, const char *text)
{
    size_t used = strlen(detail);
    snprintf(detail + used, len - used, "%s%s", used ? ", " : "", text);
}

// Names what's failing from the "checks" object (only there when our key is valid).
static void health_reasons(const cJSON *checks, char *detail, size_t len)
{
    if (cJSON_IsFalse(cJSON_GetObjectItem(checks, "agent_loaded"))) {
        detail_add(detail, len, "agente sin cargar");
    }
    if (cJSON_IsFalse(cJSON_GetObjectItem(checks, "openai_api_key_configured"))) {
        detail_add(detail, len, "falta key de OpenAI");
    }
    if (cJSON_IsFalse(cJSON_GetObjectItem(checks, "server_api_key_configured"))) {
        detail_add(detail, len, "falta API key del server");
    }
    const cJSON *mcp = cJSON_GetObjectItem(checks, "mcp_servers");
    if (cJSON_IsString(mcp)) {
        detail_add(detail, len, "sin MCPs configurados");
    } else if (cJSON_IsObject(mcp)) {
        const cJSON *s;
        cJSON_ArrayForEach(s, mcp)
        {
            if (cJSON_IsString(s) && strcmp(s->valuestring, "alive")) {
                char buf[64];
                snprintf(buf, sizeof(buf), "MCP %s caído", s->string);
                detail_add(detail, len, buf);
            }
        }
    }
    // Optional services: they don't make it degraded, but worth naming if down.
    const char *optional[] = {"redis_cache", "mongo"};
    for (int i = 0; i < 2; i++) {
        const cJSON *s = cJSON_GetObjectItem(checks, optional[i]);
        if (cJSON_IsString(s) && !strcmp(s->valuestring, "unreachable")) {
            char buf[48];
            snprintf(buf, sizeof(buf), "%s caído", i == 0 ? "Redis" : "Mongo");
            detail_add(detail, len, buf);
        }
    }
}

backend_health_t backend_health(char *detail, size_t detail_len)
{
    detail[0] = '\0';
    char url[160];
    snprintf(url, sizeof(url), "%s/health", SECRET_BACKEND_URL);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HEALTH_TIMEOUT_MS,
        .buffer_size = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        snprintf(detail, detail_len, "Sin memoria para chequear");
        return BACKEND_HEALTH_UNKNOWN;
    }
    esp_http_client_set_header(client, "X-API-Key", SECRET_API_KEY);

    backend_health_t health = BACKEND_HEALTH_DOWN;
    char *body = NULL;
    if (esp_http_client_open(client, 0) != ESP_OK) {
        snprintf(detail, detail_len, "No responde");
        goto done;
    }
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        snprintf(detail, detail_len, "HTTP %d", status);
        goto done;
    }
    body = heap_caps_calloc(1, HEALTH_MAX_BYTES + 1, MALLOC_CAP_SPIRAM);
    if (!body) {
        health = BACKEND_HEALTH_UNKNOWN;
        goto done;
    }
    int n = read_full(client, body, HEALTH_MAX_BYTES);
    cJSON *json = cJSON_ParseWithLength(body, n > 0 ? n : 0);
    const cJSON *st = cJSON_GetObjectItem(json, "status");
    if (cJSON_IsString(st) && !strcmp(st->valuestring, "ok")) {
        health = BACKEND_HEALTH_OK;
        health_reasons(cJSON_GetObjectItem(json, "checks"), detail, detail_len);  // optional ones only
    } else if (cJSON_IsString(st)) {
        health = BACKEND_HEALTH_DEGRADED;
        health_reasons(cJSON_GetObjectItem(json, "checks"), detail, detail_len);
        if (!detail[0]) {
            snprintf(detail, detail_len, "Degradado");
        }
    } else {
        snprintf(detail, detail_len, "Respuesta inválida");
    }
    cJSON_Delete(json);

done:
    if (health != BACKEND_HEALTH_OK) {
        ESP_LOGW(TAG, "health: %d (%s)", health, detail);
    }
    free(body);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return health;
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
