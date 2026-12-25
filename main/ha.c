#include "ha.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "secrets.h"

static const char *TAG = "ha";

#define RX_BUF_SIZE       (256 * 1024)  // an IR air conditioner's automation carries ~85 KB of codes
#define IO_TIMEOUT_MS     5000
#define PING_EVERY_US     (30LL * 1000 * 1000)
#define HISTORY_EVERY_US  (10LL * 60 * 1000 * 1000)
#define RETRY_MS          5000
#define MAX_TEMPLATES     8
#define MAX_HISTORY       16
#define MAX_ACS           4
#define MAX_REQS          48
#define MAX_SCANS         40

enum { ID_CONFIG = 1, ID_ENTITIES = 2, ID_LOVELACE = 3, ID_FIRST = 10 };

typedef enum { REQ_CALL, REQ_AC_DIRECT, REQ_AC_LIST, REQ_AC_SCAN, REQ_HISTORY, REQ_REGISTRY } req_kind_t;

typedef struct {
    int id;
    req_kind_t kind;
} req_t;

typedef struct {
    char *tpl;     // PSRAM copies
    char *result;
    int sub_id;
} template_t;

typedef struct {
    char id[HA_ID_LEN];
    int hours;
    float pts[HA_HISTORY_POINTS];
    int n;
    int64_t fetched_us;  // 0 = never
} history_t;

// consus-ha IR air conditioner (see consus-ha/src/ha/irClimate.ts).
typedef struct {
    int entity;  // index of the virtual climate.*
    char name[HA_NAME_LEN];
    char mode[HA_ID_LEN], temp[HA_ID_LEN], fan[HA_ID_LEN], swing[HA_ID_LEN];
    char sensor[HA_ID_LEN], humidity[HA_ID_LEN], remote[HA_ID_LEN];
    char last_mode[HA_OPTION_LEN];  // last mode other than off, for turn_on
} ac_t;

static ha_callbacks_t s_cb;
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_cmds;  // cJSON* messages without "id"
static char *s_rx;
static esp_transport_handle_t s_ws;
static int s_next_id = ID_FIRST;

// Model (guarded by s_lock)
static cJSON *s_config;
static ha_entity_t *s_ent;  // PSRAM, HA_MAX_ENTITIES
static int s_count;
static template_t s_tpl[MAX_TEMPLATES];
static int s_ntpl;
static history_t *s_hist;   // PSRAM, MAX_HISTORY
static int s_nhist;
static ac_t s_ac[MAX_ACS];
static int s_nac;

// Session (HA task only)
static req_t s_req[MAX_REQS];
static bool s_initial;      // first subscribe_entities event seen
static bool s_ac_listed;
static int s_ac_subs[MAX_ACS];
static int s_nac_subs;
static int s_hist_req;      // id of the statistics request in flight, 0 = none
static volatile bool s_hist_dirty;

void ha_lock(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}

void ha_unlock(void)
{
    xSemaphoreGiveRecursive(s_lock);
}

const cJSON *ha_dashboard(void)
{
    return s_config;
}

bool ha_loaded(void)
{
    return s_initial;
}

const ha_entity_t *ha_entity(int index)
{
    return index >= 0 && index < s_count ? &s_ent[index] : NULL;
}

int ha_entity_find(const char *entity_id)
{
    if (!entity_id) {
        return -1;
    }
    for (int i = 0; i < s_count; i++) {
        if (!strcmp(s_ent[i].id, entity_id)) {
            return i;
        }
    }
    return -1;
}

const char *ha_template(const char *tpl)
{
    for (int i = 0; i < s_ntpl; i++) {
        if (!strcmp(s_tpl[i].tpl, tpl)) {
            return s_tpl[i].result;
        }
    }
    return NULL;
}

static history_t *hist_find(const char *id)
{
    for (int i = 0; i < s_nhist; i++) {
        if (!strcmp(s_hist[i].id, id)) {
            return &s_hist[i];
        }
    }
    return NULL;
}

int ha_history(const char *entity_id, float *out, int max)
{
    const history_t *h = hist_find(entity_id);
    if (!h) {
        return 0;
    }
    int n = h->n < max ? h->n : max;
    memcpy(out, h->pts + (h->n - n), n * sizeof(float));
    return n;
}

static void hist_add(const char *id, int hours)
{
    history_t *h = hist_find(id);
    if (h) {
        if (hours > h->hours) {
            h->hours = hours;
            h->fetched_us = 0;
        }
        return;
    }
    if (s_nhist == MAX_HISTORY) {
        // Full: reuse the last slot (on-demand popups land there).
        s_nhist--;
    }
    h = &s_hist[s_nhist++];
    memset(h, 0, sizeof(*h));
    snprintf(h->id, sizeof(h->id), "%s", id);
    h->hours = hours;
}

void ha_want_history(const char *entity_id)
{
    ha_lock();
    hist_add(entity_id, 24);
    ha_unlock();
    s_hist_dirty = true;
}

static void set_status(ha_status_t status, const char *detail)
{
    ESP_LOGI(TAG, "status %d %s", status, detail ? detail : "");
    if (s_cb.on_status) {
        s_cb.on_status(status, detail);
    }
}

// Copies src into dst, cutting it to fit (HA names can be longer than our fields).
static void copy_str(char *dst, size_t size, const char *src)
{
    size_t n = 0;
    while (src && src[n] && n < size - 1) {
        n++;
    }
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static const char *str_of(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static char *psram_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

/* ----------------------------------------------------------------------------------------
 * WebSocket I/O
 * ------------------------------------------------------------------------------------- */

static bool ws_send(const char *json)
{
    int len = strlen(json);
    int n = esp_transport_ws_send_raw(s_ws, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN, json, len,
                                      IO_TIMEOUT_MS);
    if (n != len) {
        ESP_LOGW(TAG, "send failed (%d)", n);
        return false;
    }
    return true;
}

// Sends msg (taken over) with a fresh id; returns the id, or 0 on failure.
static int ws_request(cJSON *msg)
{
    int id = s_next_id++;
    cJSON_DeleteItemFromObject(msg, "id");
    cJSON_AddNumberToObject(msg, "id", id);
    char *json = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    if (!json) {
        return 0;
    }
    bool ok = ws_send(json);
    cJSON_free(json);
    return ok ? id : 0;
}

static void req_add(int id, req_kind_t kind)
{
    if (!id) {
        return;
    }
    for (int i = 0; i < MAX_REQS; i++) {
        if (!s_req[i].id) {
            s_req[i] = (req_t){.id = id, .kind = kind};
            return;
        }
    }
}

static bool req_take(int id, req_t *out)
{
    for (int i = 0; i < MAX_REQS; i++) {
        if (s_req[i].id == id) {
            *out = s_req[i];
            s_req[i].id = 0;
            return true;
        }
    }
    return false;
}

// Reads one whole message into s_rx (NUL terminated). Returns its length, 0 if nothing arrived
// within wait_ms (or a control frame was handled), -1 on error / close. Messages larger than the
// buffer are drained and reported as 0.
static int ws_recv(int wait_ms)
{
    int n = esp_transport_read(s_ws, s_rx, RX_BUF_SIZE - 1, wait_ms);
    if (n < 0) {
        ESP_LOGW(TAG, "read failed (%d)", n);
        return -1;
    }
    if (n == 0) {
        // Timeout, or a control frame the transport answered.
        return 0;
    }
    ws_transport_opcodes_t op = esp_transport_ws_get_read_opcode(s_ws);
    if (op == WS_TRANSPORT_OPCODES_CLOSE) {
        ESP_LOGW(TAG, "server closed the connection");
        return -1;
    }
    int total = esp_transport_ws_get_read_payload_len(s_ws);
    int got = n;
    bool too_big = total > RX_BUF_SIZE - 1;
    while (got < total) {
        int room = too_big ? RX_BUF_SIZE - 1 : total - got;
        char *dst = too_big ? s_rx : s_rx + got;
        int r = esp_transport_read(s_ws, dst, room < total - got ? room : total - got, IO_TIMEOUT_MS);
        if (r <= 0) {
            ESP_LOGW(TAG, "read failed mid-message (%d, %d/%d)", r, got, total);
            return -1;
        }
        got += r;
    }
    if (too_big) {
        ESP_LOGW(TAG, "skipped a %d byte message (buffer %d)", total, RX_BUF_SIZE);
        return 0;
    }
    s_rx[got] = '\0';
    return got;
}

// Waits for the reply to `id` (other messages in between are dropped: only used before any
// subscription exists). Caller frees.
static cJSON *wait_result(int id, int timeout_ms)
{
    int64_t end = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < end) {
        int n = ws_recv(500);
        if (n < 0) {
            return NULL;
        }
        if (n == 0) {
            continue;
        }
        cJSON *msg = cJSON_ParseWithLength(s_rx, n);
        const cJSON *jid = cJSON_GetObjectItem(msg, "id");
        if (cJSON_IsNumber(jid) && jid->valueint == id) {
            return msg;
        }
        cJSON_Delete(msg);
    }
    ESP_LOGW(TAG, "no reply to %d", id);
    return NULL;
}

/* ----------------------------------------------------------------------------------------
 * Entities
 * ------------------------------------------------------------------------------------- */

static int entity_add(const char *id)
{
    int i = ha_entity_find(id);
    if (i >= 0 || !strchr(id, '.')) {
        return i;
    }
    if (s_count == HA_MAX_ENTITIES) {
        ESP_LOGW(TAG, "too many entities, %s left out", id);
        return -1;
    }
    ha_entity_t *e = &s_ent[s_count];
    memset(e, 0, sizeof(*e));
    copy_str(e->id, sizeof(e->id), id);
    snprintf(e->domain, sizeof(e->domain), "%.*s", (int)(strchr(id, '.') - id), id);
    e->brightness = e->position = e->percentage = -1;
    e->volume = -1;
    e->temp_current = e->temp_target = e->humidity = NAN;
    e->min = e->max = e->step = NAN;
    return s_count++;
}

// "23.5" -> 23.5; anything that isn't a whole number ("unknown", "") -> NAN.
static float num_str(const char *s)
{
    if (!s || !s[0]) {
        return NAN;
    }
    char *end;
    float f = strtof(s, &end);
    return *end == '\0' ? f : NAN;
}

static float num_of(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return (float)v->valuedouble;
    }
    return cJSON_IsString(v) ? num_str(v->valuestring) : NAN;
}

static int list_of(const cJSON *arr, char out[][HA_OPTION_LEN])
{
    int n = 0;
    const cJSON *o;
    cJSON_ArrayForEach(o, arr)
    {
        if (cJSON_IsString(o) && n < HA_MAX_OPTIONS) {
            copy_str(out[n++], HA_OPTION_LEN, o->valuestring);
        }
    }
    return n;
}

// Sets (v != NULL) or clears (v == NULL, attribute removed) one attribute.
static void apply_attr(ha_entity_t *e, const char *key, const cJSON *v)
{
    bool num_entity = !strcmp(e->domain, "input_number") || !strcmp(e->domain, "number");
    if (!strcmp(key, "friendly_name")) {
        copy_str(e->name, sizeof(e->name), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "icon")) {
        copy_str(e->icon, sizeof(e->icon), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "unit_of_measurement")) {
        copy_str(e->unit, sizeof(e->unit), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "device_class")) {
        copy_str(e->device_class, sizeof(e->device_class), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "brightness")) {
        e->brightness = cJSON_IsNumber(v) ? v->valueint : -1;
    } else if (!strcmp(key, "current_position")) {
        e->position = cJSON_IsNumber(v) ? v->valueint : -1;
    } else if (!strcmp(key, "percentage")) {
        e->percentage = cJSON_IsNumber(v) ? v->valueint : -1;
    } else if (!strcmp(key, "volume_level")) {
        e->volume = cJSON_IsNumber(v) ? (float)v->valuedouble : -1;
    } else if (!strcmp(key, "current_temperature")) {
        e->temp_current = num_of(v);
    } else if (!strcmp(key, "temperature")) {
        e->temp_target = num_of(v);
    } else if (!strcmp(key, "current_humidity")) {
        e->humidity = num_of(v);
    } else if (!strcmp(key, "min_temp") || (num_entity && !strcmp(key, "min"))) {
        e->min = num_of(v);
    } else if (!strcmp(key, "max_temp") || (num_entity && !strcmp(key, "max"))) {
        e->max = num_of(v);
    } else if (!strcmp(key, "target_temp_step") || (num_entity && !strcmp(key, "step"))) {
        e->step = num_of(v);
    } else if (!strcmp(key, "hvac_modes") || !strcmp(key, "options")) {
        e->n_options = list_of(v, e->options);
    } else if (!strcmp(key, "fan_mode")) {
        copy_str(e->fan_mode, sizeof(e->fan_mode), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "fan_modes")) {
        e->n_fan_modes = list_of(v, e->fan_modes);
    } else if (!strcmp(key, "media_title")) {
        copy_str(e->media_title, sizeof(e->media_title), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "media_artist")) {
        copy_str(e->media_artist, sizeof(e->media_artist), cJSON_IsString(v) ? v->valuestring : NULL);
    } else if (!strcmp(key, "supported_color_modes")) {
        e->color_temp = e->dimmable = false;
        const cJSON *m;
        cJSON_ArrayForEach(m, v)
        {
            if (cJSON_IsString(m)) {
                e->color_temp |= !strcmp(m->valuestring, "color_temp");
                e->dimmable |= strcmp(m->valuestring, "onoff") != 0;
            }
        }
    }
}

// A compressed state from subscribe_entities: {"s": state, "a": {attributes}}.
static void apply_state(ha_entity_t *e, const cJSON *st)
{
    const char *s = str_of(st, "s");
    if (s) {
        copy_str(e->state, sizeof(e->state), s);
        e->has_state = true;
    }
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItem(st, "a"))
    {
        apply_attr(e, a->string, a);
    }
}

/* ----------------------------------------------------------------------------------------
 * consus-ha IR air conditioners
 * ------------------------------------------------------------------------------------- */

static const ha_entity_t *ent_by_id(const char *id)
{
    return id[0] ? ha_entity(ha_entity_find(id)) : NULL;
}

// Rebuilds the virtual climate from its helpers, like consus-ha's IrClimateLayer.build().
static void ac_refresh(ac_t *ac)
{
    ha_entity_t *e = &s_ent[ac->entity];
    const ha_entity_t *mode = ent_by_id(ac->mode), *temp = ent_by_id(ac->temp);
    const ha_entity_t *fan = ent_by_id(ac->fan), *remote = ent_by_id(ac->remote);
    const ha_entity_t *sensor = ent_by_id(ac->sensor), *hum = ent_by_id(ac->humidity);
    if (!mode || !temp || !mode->has_state) {
        return;
    }
    bool unavailable = remote && remote->has_state && !strcmp(remote->state, "unavailable");
    copy_str(e->state, sizeof(e->state), unavailable ? "unavailable" : mode->state);
    e->has_state = true;
    if (strcmp(mode->state, "off") && strcmp(mode->state, "unavailable") && strcmp(mode->state, "unknown")) {
        copy_str(ac->last_mode, sizeof(ac->last_mode), mode->state);
    }
    copy_str(e->name, sizeof(e->name), ac->name);
    copy_str(e->icon, sizeof(e->icon), mode->icon[0] ? mode->icon : "mdi:air-conditioner");
    e->n_options = mode->n_options;
    memcpy(e->options, mode->options, sizeof(e->options));
    e->temp_target = temp->has_state ? num_str(temp->state) : NAN;
    e->min = temp->min;
    e->max = temp->max;
    e->step = temp->step;
    e->temp_current = sensor && sensor->has_state ? num_str(sensor->state) : NAN;
    e->humidity = hum && hum->has_state ? num_str(hum->state) : NAN;
    if (fan) {
        copy_str(e->fan_mode, sizeof(e->fan_mode), fan->state);
        e->n_fan_modes = fan->n_options;
        memcpy(e->fan_modes, fan->options, sizeof(e->fan_modes));
    }
    copy_str(e->unit, sizeof(e->unit), "°C");
}

static bool ac_uses(const ac_t *ac, const char *id)
{
    return !strcmp(ac->mode, id) || !strcmp(ac->temp, id) || !strcmp(ac->fan, id) || !strcmp(ac->swing, id) ||
           !strcmp(ac->sensor, id) || !strcmp(ac->humidity, id) || !strcmp(ac->remote, id);
}

static ac_t *ac_of(const char *entity_id)
{
    for (int i = 0; i < s_nac; i++) {
        if (!strcmp(s_ent[s_ac[i].entity].id, entity_id)) {
            return &s_ac[i];
        }
    }
    return NULL;
}

// An automation config: if it's a consus-ha IR AC for a climate.* the dashboard shows but HA
// doesn't have, registers it and subscribes to its helpers.
static void ac_try_register(const cJSON *config)
{
    const char *cid = str_of(config, "id");
    const cJSON *def = cJSON_GetObjectItem(cJSON_GetObjectItem(config, "variables"), "ac");
    if (!cid || strncmp(cid, "consus_ac_", 10) || !def || !str_of(def, "slug") || !str_of(def, "mode") ||
        !str_of(def, "temp") || !str_of(def, "remote")) {
        return;
    }
    char climate[HA_ID_LEN];
    snprintf(climate, sizeof(climate), "climate.%s", str_of(def, "slug"));

    ha_lock();
    int idx = ha_entity_find(climate);
    if (idx < 0 || s_ent[idx].exists || s_ent[idx].virtual_ac || s_nac == MAX_ACS) {
        ha_unlock();
        return;
    }
    ac_t *ac = &s_ac[s_nac++];
    memset(ac, 0, sizeof(*ac));
    ac->entity = idx;
    copy_str(ac->name, sizeof(ac->name), str_of(def, "name"));
    copy_str(ac->mode, sizeof(ac->mode), str_of(def, "mode"));
    copy_str(ac->temp, sizeof(ac->temp), str_of(def, "temp"));
    copy_str(ac->fan, sizeof(ac->fan), str_of(def, "fan"));
    copy_str(ac->swing, sizeof(ac->swing), str_of(def, "swing"));
    copy_str(ac->sensor, sizeof(ac->sensor), str_of(def, "sensor"));
    copy_str(ac->humidity, sizeof(ac->humidity), str_of(def, "humidity"));
    copy_str(ac->remote, sizeof(ac->remote), str_of(def, "remote"));
    s_ent[idx].virtual_ac = true;
    s_ent[idx].exists = true;
    const char *helpers[] = {ac->mode, ac->temp, ac->fan, ac->swing, ac->sensor, ac->humidity, ac->remote};
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "type", "subscribe_entities");
    cJSON *ids = cJSON_AddArrayToObject(req, "entity_ids");
    for (size_t i = 0; i < sizeof(helpers) / sizeof(helpers[0]); i++) {
        if (helpers[i][0] && entity_add(helpers[i]) >= 0) {
            cJSON_AddItemToArray(ids, cJSON_CreateString(helpers[i]));
        }
    }
    ha_unlock();
    ESP_LOGI(TAG, "%s: consus-ha IR air conditioner (%s)", climate, ac->mode);
    int id = ws_request(req);
    if (id && s_nac_subs < MAX_ACS) {
        s_ac_subs[s_nac_subs++] = id;
    }
}

// After the first state snapshot: climate.* the dashboard shows that HA doesn't know may be
// consus-ha IR ACs. Their automation is usually automation.aire_acondicionado_<slug>; if not,
// all automations get checked (once).
static void ac_discover(void)
{
    ha_lock();
    for (int i = 0; i < s_count; i++) {
        const ha_entity_t *e = &s_ent[i];
        if (strcmp(e->domain, "climate") || e->exists) {
            continue;
        }
        char autom[HA_ID_LEN + 32];
        snprintf(autom, sizeof(autom), "automation.aire_acondicionado_%s", e->id + 8);
        cJSON *req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "type", "automation/config");
        cJSON_AddStringToObject(req, "entity_id", autom);
        req_add(ws_request(req), REQ_AC_DIRECT);
    }
    ha_unlock();
}

static bool ac_missing(void)
{
    bool missing = false;
    ha_lock();
    for (int i = 0; i < s_count; i++) {
        missing |= !strcmp(s_ent[i].domain, "climate") && !s_ent[i].exists;
    }
    ha_unlock();
    return missing;
}

static void ac_scan(const cJSON *display)
{
    int sent = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItem(display, "entities"))
    {
        const char *id = str_of(e, "ei");
        if (!id || strncmp(id, "automation.", 11) || sent == MAX_SCANS) {
            continue;
        }
        cJSON *req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "type", "automation/config");
        cJSON_AddStringToObject(req, "entity_id", id);
        req_add(ws_request(req), REQ_AC_SCAN);
        sent++;
    }
}

/* ----------------------------------------------------------------------------------------
 * Events
 * ------------------------------------------------------------------------------------- */

static void notify_entities(const bool *changed)
{
    for (int i = 0; i < s_count && s_cb.on_entity; i++) {
        if (changed[i]) {
            s_cb.on_entity(i);
        }
    }
}

// `first`: the initial snapshot; every entity is refreshed (the ones missing from it don't exist).
static void handle_entities_event(const cJSON *event, bool first)
{
    static bool changed[HA_MAX_ENTITIES];
    memset(changed, first, sizeof(changed));

    ha_lock();
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(event, "a"))
    {
        int i = ha_entity_find(item->string);
        if (i >= 0) {
            s_ent[i].exists = true;
            apply_state(&s_ent[i], item);
            changed[i] = true;
        }
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(event, "c"))
    {
        int i = ha_entity_find(item->string);
        if (i < 0) {
            continue;
        }
        const cJSON *plus = cJSON_GetObjectItem(item, "+");
        if (plus) {
            apply_state(&s_ent[i], plus);
        }
        const cJSON *key;
        cJSON_ArrayForEach(key, cJSON_GetObjectItem(cJSON_GetObjectItem(item, "-"), "a"))
        {
            if (cJSON_IsString(key)) {
                apply_attr(&s_ent[i], key->valuestring, NULL);
            }
        }
        changed[i] = true;
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(event, "r"))
    {
        int i = cJSON_IsString(item) ? ha_entity_find(item->valuestring) : -1;
        if (i >= 0) {
            copy_str(s_ent[i].state, sizeof(s_ent[i].state), "unavailable");
            changed[i] = true;
        }
    }
    // Virtual ACs follow their helpers.
    for (int a = 0; a < s_nac; a++) {
        for (int i = 0; i < s_count; i++) {
            if (changed[i] && ac_uses(&s_ac[a], s_ent[i].id)) {
                ac_refresh(&s_ac[a]);
                changed[s_ac[a].entity] = true;
                break;
            }
        }
    }
    ha_unlock();
    notify_entities(changed);
}

static void handle_template_event(int index, const cJSON *event)
{
    const cJSON *res = cJSON_GetObjectItem(event, "result");
    char *text = NULL;
    if (cJSON_IsString(res)) {
        text = psram_strdup(res->valuestring);
    } else if (res) {
        char *printed = cJSON_PrintUnformatted(res);
        if (printed) {
            text = psram_strdup(printed);
            cJSON_free(printed);
        }
    } else if (str_of(event, "error")) {
        text = psram_strdup(str_of(event, "error"));
    }
    if (!text) {
        return;
    }
    ha_lock();
    free(s_tpl[index].result);
    s_tpl[index].result = text;
    ha_unlock();
    if (s_cb.on_data) {
        s_cb.on_data();
    }
}

static void handle_history_result(const cJSON *result)
{
    ha_lock();
    for (int i = 0; i < s_nhist; i++) {
        history_t *h = &s_hist[i];
        const cJSON *rows = cJSON_GetObjectItem(result, h->id);
        h->n = 0;
        int total = cJSON_GetArraySize(rows);
        int skip = total > HA_HISTORY_POINTS ? total - HA_HISTORY_POINTS : 0;
        const cJSON *row;
        cJSON_ArrayForEach(row, rows)
        {
            if (skip > 0) {
                skip--;
                continue;
            }
            float v = num_of(cJSON_GetObjectItem(row, "mean"));
            if (isnan(v)) {
                v = num_of(cJSON_GetObjectItem(row, "state"));
            }
            if (!isnan(v) && h->n < HA_HISTORY_POINTS) {
                h->pts[h->n++] = v;
            }
        }
    }
    ha_unlock();
    if (s_cb.on_data) {
        s_cb.on_data();
    }
}

// Names the user gave in the entity registry ({entity_id: entry or null}). consus-ha shows
// these instead of friendly_name, which has the device name in front ("up-cort-com Subir cortinas").
static void handle_registry_result(const cJSON *result)
{
    static bool changed[HA_MAX_ENTITIES];
    memset(changed, 0, sizeof(changed));
    ha_lock();
    const cJSON *entry;
    cJSON_ArrayForEach(entry, result)
    {
        int i = ha_entity_find(entry->string);
        const char *name = str_of(entry, "name");
        if (i >= 0 && strcmp(s_ent[i].reg_name, name ? name : "")) {
            copy_str(s_ent[i].reg_name, sizeof(s_ent[i].reg_name), name);
            changed[i] = true;
            ESP_LOGI(TAG, "%s: registry name '%s'", s_ent[i].id, s_ent[i].reg_name);
        }
    }
    ha_unlock();
    notify_entities(changed);
}

static void handle_result(int id, const cJSON *msg)
{
    req_t req;
    if (!req_take(id, &req)) {
        if (!cJSON_IsTrue(cJSON_GetObjectItem(msg, "success"))) {
            ESP_LOGW(TAG, "request %d failed: %.200s", id, s_rx);
        }
        return;
    }
    bool ok = cJSON_IsTrue(cJSON_GetObjectItem(msg, "success"));
    const cJSON *result = cJSON_GetObjectItem(msg, "result");
    switch (req.kind) {
    case REQ_CALL:
        if (!ok) {
            ESP_LOGW(TAG, "service call failed: %.200s", s_rx);
        }
        break;
    case REQ_AC_DIRECT:
    case REQ_AC_SCAN:
        if (ok) {
            ac_try_register(cJSON_GetObjectItem(result, "config"));
        }
        if (req.kind == REQ_AC_DIRECT && !s_ac_listed && ac_missing()) {
            s_ac_listed = true;
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "type", "config/entity_registry/list_for_display");
            req_add(ws_request(r), REQ_AC_LIST);
        }
        break;
    case REQ_AC_LIST:
        if (ok && ac_missing()) {
            ac_scan(result);
        }
        break;
    case REQ_REGISTRY:
        if (ok) {
            handle_registry_result(result);
        }
        break;
    case REQ_HISTORY:
        s_hist_req = 0;
        if (ok) {
            handle_history_result(result);
        }
        break;
    }
}

/* ----------------------------------------------------------------------------------------
 * Service calls
 * ------------------------------------------------------------------------------------- */

static cJSON *call_msg(const char *domain, const char *service, const char *entity_id, cJSON *data)
{
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "call_service");
    cJSON_AddStringToObject(msg, "domain", domain);
    cJSON_AddStringToObject(msg, "service", service);
    if (entity_id) {
        cJSON *target = cJSON_AddObjectToObject(msg, "target");
        cJSON_AddStringToObject(target, "entity_id", entity_id);
    }
    cJSON_AddItemToObject(msg, "service_data", data ? data : cJSON_CreateObject());
    return msg;
}

static void queue_msg(cJSON *msg)
{
    if (!s_cmds || xQueueSend(s_cmds, &msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "command queue full");
        cJSON_Delete(msg);
    }
}

static bool is_toggle_domain(const char *d)
{
    return !strcmp(d, "light") || !strcmp(d, "switch") || !strcmp(d, "fan") || !strcmp(d, "input_boolean") ||
           !strcmp(d, "automation");
}

// Optimistic local update, so the tile reacts before HA confirms.
static bool optimistic(ha_entity_t *e, const char *service, const cJSON *data)
{
    const char *d = e->domain;
    float v;
    if (is_toggle_domain(d) && (!strcmp(service, "toggle") || !strcmp(service, "turn_on") || !strcmp(service, "turn_off"))) {
        bool on = !strcmp(service, "toggle") ? strcmp(e->state, "on") != 0 : !strcmp(service, "turn_on");
        copy_str(e->state, sizeof(e->state), on ? "on" : "off");
        if (!isnan(v = num_of(cJSON_GetObjectItem(data, "brightness_pct")))) {
            e->brightness = (int)(v * 255 / 100);
        }
        if (!isnan(v = num_of(cJSON_GetObjectItem(data, "percentage")))) {
            e->percentage = (int)v;
        }
        return true;
    }
    if (!strcmp(d, "climate")) {
        const char *mode = str_of(data, "hvac_mode");
        if (!strcmp(service, "turn_off")) {
            mode = "off";
        }
        if (mode) {
            copy_str(e->state, sizeof(e->state), mode);
        }
        if (!isnan(v = num_of(cJSON_GetObjectItem(data, "temperature")))) {
            e->temp_target = v;
        }
        if (str_of(data, "fan_mode")) {
            copy_str(e->fan_mode, sizeof(e->fan_mode), str_of(data, "fan_mode"));
        }
        return true;
    }
    if (!strcmp(service, "select_option") && str_of(data, "option")) {
        copy_str(e->state, sizeof(e->state), str_of(data, "option"));
        return true;
    }
    if (!strcmp(service, "set_value") && !isnan(v = num_of(cJSON_GetObjectItem(data, "value")))) {
        snprintf(e->state, sizeof(e->state), "%g", v);
        return true;
    }
    if (!strcmp(service, "set_cover_position") && !isnan(v = num_of(cJSON_GetObjectItem(data, "position")))) {
        e->position = (int)v;
        return true;
    }
    if (!strcmp(service, "set_percentage") && !isnan(v = num_of(cJSON_GetObjectItem(data, "percentage")))) {
        e->percentage = (int)v;
        copy_str(e->state, sizeof(e->state), v > 0 ? "on" : "off");
        return true;
    }
    if (!strcmp(service, "volume_set") && !isnan(v = num_of(cJSON_GetObjectItem(data, "volume_level")))) {
        e->volume = v;
        return true;
    }
    return false;
}

void ha_call(const char *entity_id, const char *service, cJSON *data)
{
    char domain[24];
    const char *dot = strchr(entity_id, '.');
    snprintf(domain, sizeof(domain), "%.*s", (int)(dot ? dot - entity_id : 0), entity_id);

    ha_lock();
    int i = ha_entity_find(entity_id);
    bool notify = i >= 0 && s_ent[i].has_state && optimistic(&s_ent[i], service, data);
    ha_unlock();
    if (notify && s_cb.on_entity) {
        s_cb.on_entity(i);
    }
    ESP_LOGI(TAG, "call %s.%s %s", domain, service, entity_id);
    queue_msg(call_msg(domain, service, entity_id, data));
}

void ha_perform(const cJSON *action, const char *entity_id)
{
    const char *svc = str_of(action, "perform_action");
    if (!svc) {
        svc = str_of(action, "service");
    }
    const char *dot = svc ? strchr(svc, '.') : NULL;
    if (!dot) {
        return;
    }
    char domain[32];
    snprintf(domain, sizeof(domain), "%.*s", (int)(dot - svc), svc);

    cJSON *data = cJSON_CreateObject();
    const char *keys[] = {"service_data", "data"};
    for (int k = 0; k < 2; k++) {
        const cJSON *item;
        cJSON_ArrayForEach(item, cJSON_GetObjectItem(action, keys[k]))
        {
            cJSON_DeleteItemFromObject(data, item->string);
            cJSON_AddItemToObject(data, item->string, cJSON_Duplicate(item, true));
        }
    }
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "call_service");
    cJSON_AddStringToObject(msg, "domain", domain);
    cJSON_AddStringToObject(msg, "service", dot + 1);
    const cJSON *target = cJSON_GetObjectItem(action, "target");
    if (target) {
        cJSON_AddItemToObject(msg, "target", cJSON_Duplicate(target, true));
    } else if (!cJSON_GetObjectItem(data, "entity_id") && entity_id) {
        cJSON *t = cJSON_AddObjectToObject(msg, "target");
        cJSON_AddStringToObject(t, "entity_id", entity_id);
    }
    cJSON_AddItemToObject(msg, "service_data", data);
    ESP_LOGI(TAG, "perform %s", svc);
    queue_msg(msg);
}

static void send_helper(const char *domain, const char *service, const char *entity, const char *key, cJSON *value)
{
    cJSON *data = cJSON_CreateObject();
    cJSON_AddItemToObject(data, key, value);
    req_add(ws_request(call_msg(domain, service, entity, data)), REQ_CALL);
}

// climate.* calls on a consus-ha IR AC become changes to its helpers (its automation sends
// the infrared code), like consus-ha's virtualCall().
static void ac_call(ac_t *ac, const char *service, const cJSON *data)
{
    ha_lock();
    const ha_entity_t *mode = ent_by_id(ac->mode), *temp = ent_by_id(ac->temp);
    char cur[HA_OPTION_LEN] = "off", resume[HA_OPTION_LEN] = "";
    float tmin = 16, tmax = 30, tstep = 1;
    if (mode) {
        copy_str(cur, sizeof(cur), mode->state);
        // turn_on resumes the last mode; else cool, else the first one that isn't off.
        if (ac->last_mode[0]) {
            copy_str(resume, sizeof(resume), ac->last_mode);
        }
        for (int i = 0; i < mode->n_options && !resume[0]; i++) {
            if (!strcmp(mode->options[i], "cool")) {
                copy_str(resume, sizeof(resume), "cool");
            }
        }
        for (int i = 0; i < mode->n_options && !resume[0]; i++) {
            if (strcmp(mode->options[i], "off")) {
                copy_str(resume, sizeof(resume), mode->options[i]);
            }
        }
    }
    if (temp) {
        tmin = isnan(temp->min) ? tmin : temp->min;
        tmax = isnan(temp->max) ? tmax : temp->max;
        tstep = isnan(temp->step) || temp->step <= 0 ? tstep : temp->step;
    }
    ha_unlock();

    const char *hvac = str_of(data, "hvac_mode");
    if (!strcmp(service, "set_temperature")) {
        float t = num_of(cJSON_GetObjectItem(data, "temperature"));
        if (!isnan(t)) {
            t = roundf(t / tstep) * tstep;
            t = t < tmin ? tmin : t > tmax ? tmax : t;
            send_helper("input_number", "set_value", ac->temp, "value", cJSON_CreateNumber(t));
        }
    } else if (!strcmp(service, "set_fan_mode") && ac->fan[0] && str_of(data, "fan_mode")) {
        send_helper("input_select", "select_option", ac->fan, "option", cJSON_CreateString(str_of(data, "fan_mode")));
    } else if (!strcmp(service, "set_swing_mode") && ac->swing[0] && str_of(data, "swing_mode")) {
        send_helper("input_select", "select_option", ac->swing, "option", cJSON_CreateString(str_of(data, "swing_mode")));
    } else if (!strcmp(service, "turn_on")) {
        hvac = resume;
    } else if (!strcmp(service, "turn_off")) {
        hvac = "off";
    } else if (!strcmp(service, "toggle")) {
        hvac = !strcmp(cur, "off") ? resume : "off";
    } else if (strcmp(service, "set_hvac_mode")) {
        ESP_LOGW(TAG, "%s doesn't understand climate.%s", ac->name, service);
    }
    if (hvac && hvac[0]) {
        send_helper("input_select", "select_option", ac->mode, "option", cJSON_CreateString(hvac));
    }
}

static void send_cmd(cJSON *msg)
{
    const char *target = str_of(cJSON_GetObjectItem(msg, "target"), "entity_id");
    const char *domain = str_of(msg, "domain");
    if (target && domain && (!strcmp(domain, "climate") || !strcmp(domain, "homeassistant"))) {
        ha_lock();
        ac_t *ac = ac_of(target);
        ha_unlock();
        if (ac) {
            ac_call(ac, str_of(msg, "service"), cJSON_GetObjectItem(msg, "service_data"));
            cJSON_Delete(msg);
            return;
        }
    }
    req_add(ws_request(msg), REQ_CALL);
}

/* ----------------------------------------------------------------------------------------
 * Dashboard
 * ------------------------------------------------------------------------------------- */

// Every entity the dashboard references ("entity": "x.y", "entities": [...]), the markdown
// templates and the entities with graphs.
static void collect(const cJSON *node)
{
    if (cJSON_IsArray(node)) {
        const cJSON *c;
        cJSON_ArrayForEach(c, node)
        {
            collect(c);
        }
        return;
    }
    if (!cJSON_IsObject(node)) {
        return;
    }
    const char *type = str_of(node, "type");
    const char *entity = str_of(node, "entity");
    if (entity) {
        entity_add(entity);
    }
    const cJSON *ents = cJSON_GetObjectItem(node, "entities");
    const cJSON *hours = cJSON_GetObjectItem(node, "hours_to_show");
    int h = cJSON_IsNumber(hours) ? hours->valueint : 24;
    bool graph = type && (!strcmp(type, "history-graph") || !strcmp(type, "statistics-graph"));
    const cJSON *e;
    cJSON_ArrayForEach(e, ents)
    {
        const char *id = cJSON_IsString(e) ? e->valuestring : str_of(e, "entity");
        if (id) {
            entity_add(id);
            if (graph) {
                hist_add(id, h);
            }
        }
    }
    if (type && !strcmp(type, "sensor") && entity) {
        hist_add(entity, h);
    }
    const char *content = str_of(node, "content");
    if (type && !strcmp(type, "markdown") && content && (strstr(content, "{{") || strstr(content, "{%")) &&
        s_ntpl < MAX_TEMPLATES && !ha_template(content)) {
        s_tpl[s_ntpl].tpl = psram_strdup(content);
        s_tpl[s_ntpl].result = NULL;
        s_tpl[s_ntpl].sub_id = 0;
        if (s_tpl[s_ntpl].tpl) {
            s_ntpl++;
        }
    }
    const cJSON *child;
    cJSON_ArrayForEach(child, node)
    {
        if (cJSON_IsArray(child) || cJSON_IsObject(child)) {
            if (strcmp(child->string ? child->string : "", "entities")) {
                collect(child);
            }
        }
    }
}

static void model_reset(void)
{
    cJSON_Delete(s_config);
    s_config = NULL;
    s_count = 0;
    for (int i = 0; i < s_ntpl; i++) {
        free(s_tpl[i].tpl);
        free(s_tpl[i].result);
    }
    s_ntpl = 0;
    s_nhist = 0;
    s_nac = 0;
}

static bool load_dashboard(void)
{
    cJSON *req = cJSON_CreateObject();
    cJSON_AddNumberToObject(req, "id", ID_CONFIG);
    cJSON_AddStringToObject(req, "type", "lovelace/config");
    cJSON_AddStringToObject(req, "url_path", HA_DASHBOARD);
    char *json = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    bool sent = json && ws_send(json);
    cJSON_free(json);
    if (!sent) {
        return false;
    }
    cJSON *res = wait_result(ID_CONFIG, 10000);
    if (!res) {
        set_status(HA_ERROR, "consus-ha no respondió");
        return false;
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItem(res, "success"))) {
        ESP_LOGW(TAG, "lovelace/config failed: %.300s", s_rx);
        cJSON_Delete(res);
        set_status(HA_ERROR, "No encontré el panel «" HA_DASHBOARD "»");
        return false;
    }
    cJSON *config = cJSON_DetachItemFromObject(res, "result");
    cJSON_Delete(res);

    ha_lock();
    model_reset();
    s_config = config;
    collect(config);
    int n = s_count, nt = s_ntpl, nh = s_nhist;
    ha_unlock();
    ESP_LOGI(TAG, "panel " HA_DASHBOARD ": %d views, %d entities, %d templates, %d graphs",
             cJSON_GetArraySize(cJSON_GetObjectItem(config, "views")), n, nt, nh);
    if (s_cb.on_layout) {
        s_cb.on_layout();
    }
    return true;
}

static bool subscribe(void)
{
    cJSON *req = cJSON_CreateObject();
    cJSON_AddNumberToObject(req, "id", ID_ENTITIES);
    cJSON_AddStringToObject(req, "type", "subscribe_entities");
    cJSON *ids = cJSON_AddArrayToObject(req, "entity_ids");
    ha_lock();
    for (int i = 0; i < s_count; i++) {
        cJSON_AddItemToArray(ids, cJSON_CreateString(s_ent[i].id));
    }
    ha_unlock();
    char *json = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    bool ok = json && ws_send(json);
    cJSON_free(json);
    if (!ok) {
        return false;
    }
    // Dashboard edits (consus-ha saves to HA) fire "lovelace_updated": reload on it.
    char ev[96];
    snprintf(ev, sizeof(ev), "{\"id\":%d,\"type\":\"subscribe_events\",\"event_type\":\"lovelace_updated\"}",
             ID_LOVELACE);
    if (!ws_send(ev)) {
        return false;
    }
    // Fixed ids (above) go first: HA wants ids to only increase.
    cJSON *reg = cJSON_CreateObject();
    cJSON_AddStringToObject(reg, "type", "config/entity_registry/get_entries");
    cJSON *reg_ids = cJSON_AddArrayToObject(reg, "entity_ids");
    ha_lock();
    for (int i = 0; i < s_count; i++) {
        cJSON_AddItemToArray(reg_ids, cJSON_CreateString(s_ent[i].id));
    }
    ha_unlock();
    req_add(ws_request(reg), REQ_REGISTRY);
    for (int i = 0; i < s_ntpl; i++) {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "type", "render_template");
        cJSON_AddStringToObject(t, "template", s_tpl[i].tpl);
        cJSON_AddBoolToObject(t, "report_errors", true);
        s_tpl[i].sub_id = ws_request(t);
    }
    return true;
}

// True when a lovelace_updated event is about our dashboard.
static bool is_our_dashboard_update(const cJSON *event)
{
    const char *url = str_of(cJSON_GetObjectItem(event, "data"), "url_path");
    return url && !strcmp(url, HA_DASHBOARD);
}

/* ----------------------------------------------------------------------------------------
 * History (hourly statistics)
 * ------------------------------------------------------------------------------------- */

static bool clock_ok(void)
{
    return time(NULL) > 1700000000;
}

static void history_maybe_fetch(void)
{
    if (s_hist_req || !clock_ok()) {
        return;
    }
    int64_t now = esp_timer_get_time();
    cJSON *ids = cJSON_CreateArray();
    int hours = 0;
    ha_lock();
    bool due = false;
    for (int i = 0; i < s_nhist; i++) {
        due |= !s_hist[i].fetched_us || now - s_hist[i].fetched_us > HISTORY_EVERY_US;
    }
    for (int i = 0; due && i < s_nhist; i++) {
        cJSON_AddItemToArray(ids, cJSON_CreateString(s_hist[i].id));
        s_hist[i].fetched_us = now;
        hours = s_hist[i].hours > hours ? s_hist[i].hours : hours;
    }
    ha_unlock();
    s_hist_dirty = false;
    if (!due) {
        cJSON_Delete(ids);
        return;
    }
    hours = hours < 1 ? 24 : hours > HA_HISTORY_POINTS ? HA_HISTORY_POINTS : hours;
    time_t start = time(NULL) - (time_t)hours * 3600;
    struct tm tm;
    gmtime_r(&start, &tm);
    char iso[32];
    strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%SZ", &tm);
    cJSON *req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "type", "recorder/statistics_during_period");
    cJSON_AddStringToObject(req, "start_time", iso);
    cJSON_AddItemToObject(req, "statistic_ids", ids);
    cJSON_AddStringToObject(req, "period", "hour");
    cJSON *types = cJSON_AddArrayToObject(req, "types");
    cJSON_AddItemToArray(types, cJSON_CreateString("mean"));
    cJSON_AddItemToArray(types, cJSON_CreateString("state"));
    s_hist_req = ws_request(req);
    req_add(s_hist_req, REQ_HISTORY);
}

/* ----------------------------------------------------------------------------------------
 * Session
 * ------------------------------------------------------------------------------------- */

// SECRET_CONSUS_HA_URL: http://host[:port][/prefix]
static bool parse_url(char *host, size_t host_len, int *port, char *path, size_t path_len)
{
    const char *p = strstr(SECRET_CONSUS_HA_URL, "://");
    p = p ? p + 3 : SECRET_CONSUS_HA_URL;
    const char *slash = strchr(p, '/');
    const char *colon = strchr(p, ':');
    if (colon && slash && colon > slash) {
        colon = NULL;
    }
    size_t len = colon ? (size_t)(colon - p) : slash ? (size_t)(slash - p) : strlen(p);
    if (len == 0 || len >= host_len) {
        return false;
    }
    memcpy(host, p, len);
    host[len] = '\0';
    *port = colon ? atoi(colon + 1) : 80;
    const char *prefix = slash ? slash : "";
    size_t plen = strlen(prefix);
    while (plen && prefix[plen - 1] == '/') {
        plen--;
    }
    snprintf(path, path_len, "%.*s/api/websocket", (int)plen, prefix);
    return true;
}

static bool authenticate(void)
{
    // HA greets with auth_required and then expects the token. The greeting often arrives in
    // the same packet as the handshake and stays in the ws transport's internal buffer, which
    // the socket poll inside esp_transport_read doesn't see: waiting for it can hang until HA
    // drops us (10 s without auth). So send the token right away and skip the greeting.
    cJSON *auth = cJSON_CreateObject();
    cJSON_AddStringToObject(auth, "type", "auth");
    cJSON_AddStringToObject(auth, "access_token", SECRET_HA_TOKEN);
    char *json = cJSON_PrintUnformatted(auth);
    cJSON_Delete(auth);
    bool sent = json && ws_send(json);
    cJSON_free(json);
    if (!sent) {
        return false;
    }
    int n;
    int64_t end = esp_timer_get_time() + 10LL * 1000 * 1000;
    do {
        n = ws_recv(1000);
    } while ((n == 0 || strstr(s_rx, "auth_required")) && n >= 0 && esp_timer_get_time() < end);
    if (n <= 0) {
        set_status(HA_ERROR, "consus-ha no respondió");
        return false;
    }
    if (!strstr(s_rx, "\"auth_ok\"")) {
        set_status(HA_ERROR, "Token de Home Assistant inválido");
        return false;
    }
    return true;
}

static bool is_ac_sub(int id)
{
    for (int i = 0; i < s_nac_subs; i++) {
        if (s_ac_subs[i] == id) {
            return true;
        }
    }
    return false;
}

static int template_of_sub(int id)
{
    for (int i = 0; i < s_ntpl; i++) {
        if (s_tpl[i].sub_id == id) {
            return i;
        }
    }
    return -1;
}

// Returns true when the session ended because the dashboard changed (reload right away).
static bool run_session(void)
{
    bool reload = false;
    char host[64], path[96];
    int port;
    if (!parse_url(host, sizeof(host), &port, path, sizeof(path))) {
        set_status(HA_ERROR, "SECRET_CONSUS_HA_URL inválida");
        vTaskDelay(portMAX_DELAY);
    }

    set_status(HA_CONNECTING, NULL);
    esp_transport_handle_t tcp = esp_transport_tcp_init();
    s_ws = esp_transport_ws_init(tcp);
    esp_transport_ws_set_path(s_ws, path);
    memset(s_req, 0, sizeof(s_req));
    s_initial = s_ac_listed = false;
    s_nac_subs = 0;
    s_hist_req = 0;
    s_next_id = ID_FIRST;

    if (esp_transport_connect(s_ws, host, port, 10000) < 0) {
        set_status(HA_ERROR, "No me pude conectar a consus-ha");
        goto out;
    }
    s_rx[0] = '\0';
    if (!authenticate() || !load_dashboard() || !subscribe()) {
        goto out;
    }
    set_status(HA_CONNECTED, NULL);

    int64_t last_ping = esp_timer_get_time();
    cJSON *cmd;
    while (xQueueReceive(s_cmds, &cmd, 0) == pdTRUE) {
        cJSON_Delete(cmd);  // stale: made for the previous session
    }
    for (;;) {
        while (xQueueReceive(s_cmds, &cmd, 0) == pdTRUE) {
            send_cmd(cmd);
        }
        if (esp_timer_get_time() - last_ping > PING_EVERY_US) {
            char ping[48];
            snprintf(ping, sizeof(ping), "{\"id\":%d,\"type\":\"ping\"}", s_next_id++);
            if (!ws_send(ping)) {
                break;
            }
            last_ping = esp_timer_get_time();
            history_maybe_fetch();
        }
        if (s_hist_dirty && s_initial) {
            history_maybe_fetch();
        }
        int n = ws_recv(100);
        if (n < 0) {
            break;
        }
        if (n == 0) {
            continue;
        }
        cJSON *msg = cJSON_ParseWithLength(s_rx, n);
        if (!msg) {
            continue;
        }
        const char *type = str_of(msg, "type");
        const cJSON *jid = cJSON_GetObjectItem(msg, "id");
        int id = cJSON_IsNumber(jid) ? jid->valueint : -1;
        if (type && !strcmp(type, "event")) {
            const cJSON *event = cJSON_GetObjectItem(msg, "event");
            int t;
            if (id == ID_ENTITIES || is_ac_sub(id)) {
                bool first = id == ID_ENTITIES && !s_initial;
                s_initial |= first;
                handle_entities_event(event, first);
                if (first) {
                    ac_discover();
                    history_maybe_fetch();
                }
            } else if (id == ID_LOVELACE && is_our_dashboard_update(event)) {
                ESP_LOGI(TAG, "panel changed in consus-ha, reloading");
                reload = true;
            } else if ((t = template_of_sub(id)) >= 0) {
                handle_template_event(t, event);
            }
        } else if (type && !strcmp(type, "result")) {
            handle_result(id, msg);
        }
        cJSON_Delete(msg);
        if (reload) {
            break;
        }
    }
    if (!reload) {
        set_status(HA_ERROR, "Se cortó la conexión con consus-ha");
    }

out:
    esp_transport_close(s_ws);
    esp_transport_destroy(s_ws);  // also destroys the parent tcp transport
    s_ws = NULL;
    return reload;
}

static void ha_task(void *arg)
{
    bool sntp = false;
    for (;;) {
        if (!net_is_connected()) {
            set_status(HA_OFFLINE, NULL);
            while (!net_is_connected()) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        if (!sntp) {
            // Graph history is asked for a time window: needs the clock.
            esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            sntp = esp_netif_sntp_init(&cfg) == ESP_OK;
        }
        if (!run_session()) {
            vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
        }
    }
}

esp_err_t ha_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_cmds = xQueueCreate(16, sizeof(cJSON *));
    s_ent = heap_caps_calloc(HA_MAX_ENTITIES, sizeof(ha_entity_t), MALLOC_CAP_SPIRAM);
    s_hist = heap_caps_calloc(MAX_HISTORY, sizeof(history_t), MALLOC_CAP_SPIRAM);
    s_rx = heap_caps_malloc(RX_BUF_SIZE, MALLOC_CAP_SPIRAM);
    return s_lock && s_cmds && s_ent && s_hist && s_rx ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t ha_start(const ha_callbacks_t *cb)
{
    s_cb = *cb;
    if (xTaskCreatePinnedToCoreWithCaps(ha_task, "ha", 8192, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
