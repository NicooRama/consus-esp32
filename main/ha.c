#include "ha.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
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

#define RX_BUF_SIZE      (96 * 1024)  // largest message kept; bigger ones are skipped
#define IO_TIMEOUT_MS    5000
#define PING_EVERY_US    (30LL * 1000 * 1000)
#define RETRY_MS         5000

enum { ID_CONFIG = 1, ID_SUBSCRIBE = 2, ID_LOVELACE = 3, ID_FIRST_CALL = 100 };

typedef struct {
    int index;
    ha_action_t action;
    int value;
} ha_cmd_t;

static ha_callbacks_t s_cb;
static SemaphoreHandle_t s_lock;
static QueueHandle_t s_cmds;
static ha_item_t *s_items;  // PSRAM, HA_MAX_ITEMS
static int s_count;
static char *s_rx;
static esp_transport_handle_t s_ws;
static int s_next_id = ID_FIRST_CALL;

void ha_lock(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
}

void ha_unlock(void)
{
    xSemaphoreGiveRecursive(s_lock);
}

int ha_item_count(void)
{
    return s_count;
}

const ha_item_t *ha_item(int index)
{
    return index >= 0 && index < s_count ? &s_items[index] : NULL;
}

static void set_status(ha_status_t status, const char *detail)
{
    ESP_LOGI(TAG, "status %d %s", status, detail ? detail : "");
    if (s_cb.on_status) {
        s_cb.on_status(status, detail);
    }
}

static void copy_str(char *dst, size_t size, const char *src)
{
    snprintf(dst, size, "%s", src ? src : "");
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

static bool ws_send_obj(cJSON *msg)
{
    char *json = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    if (!json) {
        return false;
    }
    bool ok = ws_send(json);
    cJSON_free(json);
    return ok;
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
        // Timeout, or a control frame the transport answered. (The payload length below
        // still describes the previous frame, so don't look at it.)
        return 0;
    }
    ws_transport_opcodes_t op = esp_transport_ws_get_read_opcode(s_ws);
    if (op == WS_TRANSPORT_OPCODES_CLOSE) {
        ESP_LOGW(TAG, "server closed the connection");
        return -1;
    }
    int total = esp_transport_ws_get_read_payload_len(s_ws);
    if (n == 0 && total == 0) {
        return 0;  // ping/pong handled by the transport
    }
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

// Waits for the reply to `id` (other messages in between are ignored). Caller frees.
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
        if (!msg) {
            continue;
        }
        cJSON *jid = cJSON_GetObjectItem(msg, "id");
        if (cJSON_IsNumber(jid) && jid->valueint == id) {
            return msg;
        }
        cJSON_Delete(msg);
    }
    ESP_LOGW(TAG, "no reply to %d", id);
    return NULL;
}

/* ----------------------------------------------------------------------------------------
 * Dashboard -> item list
 * ------------------------------------------------------------------------------------- */

static ha_kind_t kind_of(const char *entity_id)
{
    static const struct {
        const char *prefix;
        ha_kind_t kind;
    } map[] = {
        {"light.", HA_KIND_LIGHT},          {"switch.", HA_KIND_SWITCH}, {"fan.", HA_KIND_SWITCH},
        {"input_boolean.", HA_KIND_SWITCH}, {"scene.", HA_KIND_SCENE},   {"script.", HA_KIND_SCENE},
        {"button.", HA_KIND_SCENE},         {"vacuum.", HA_KIND_VACUUM},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (!strncmp(entity_id, map[i].prefix, strlen(map[i].prefix))) {
            return map[i].kind;
        }
    }
    return HA_KIND_SENSOR;
}

static bool supported_entity(const char *entity_id)
{
    // Cards the panel can't render meaningfully.
    return strncmp(entity_id, "image.", 6) && strncmp(entity_id, "camera.", 7) &&
           strncmp(entity_id, "media_player.", 13);
}

static ha_item_t *add_item(ha_item_t *items, int *count)
{
    if (*count >= HA_MAX_ITEMS) {
        return NULL;
    }
    ha_item_t *it = &items[(*count)++];
    memset(it, 0, sizeof(*it));
    it->brightness = -1;
    return it;
}

static const char *str_of(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void add_card(ha_item_t *items, int *count, const cJSON *card, bool *section_titled, int cards_in_section)
{
    const char *type = str_of(card, "type");
    if (!type) {
        return;
    }
    if (!strcmp(type, "heading")) {
        const char *text = str_of(card, "heading");
        // Only the first heading titles a section; later ones are sub-labels we skip.
        if (*section_titled || !text || !*text) {
            return;
        }
        ha_item_t *it = add_item(items, count);
        if (it) {
            it->type = HA_ITEM_HEADING;
            it->room = cards_in_section == 1;
            copy_str(it->name, sizeof(it->name), text);
            copy_str(it->card_icon, sizeof(it->card_icon), str_of(card, "icon"));
            *section_titled = true;
        }
        return;
    }
    const char *entity = str_of(card, "entity");
    if (!entity || !supported_entity(entity)) {
        return;
    }
    ha_item_t *it = add_item(items, count);
    if (!it) {
        return;
    }
    it->type = HA_ITEM_ENTITY;
    it->kind = kind_of(entity);
    copy_str(it->entity_id, sizeof(it->entity_id), entity);
    copy_str(it->name, sizeof(it->name), str_of(card, "name"));
    copy_str(it->card_icon, sizeof(it->card_icon), str_of(card, "icon"));
    const cJSON *hide = cJSON_GetObjectItem(card, "hide_state");
    const cJSON *show = cJSON_GetObjectItem(card, "show_state");
    it->hide_state = cJSON_IsTrue(hide) || cJSON_IsFalse(show);
}

static void add_cards(ha_item_t *items, int *count, const cJSON *cards, bool *titled)
{
    int n = cJSON_GetArraySize(cards);
    const cJSON *card;
    cJSON_ArrayForEach(card, cards)
    {
        // Stacks nest cards: flatten them.
        const cJSON *inner = cJSON_GetObjectItem(card, "cards");
        if (cJSON_IsArray(inner)) {
            add_cards(items, count, inner, titled);
        } else {
            add_card(items, count, card, titled, n);
        }
    }
}

// Understands "sections" views (grids of tiles/headings) and classic masonry views (cards,
// entities cards). Returns the number of items written.
static int parse_dashboard(const cJSON *config, ha_item_t *items)
{
    int count = 0;
    const cJSON *view;
    cJSON_ArrayForEach(view, cJSON_GetObjectItem(config, "views"))
    {
        const cJSON *section;
        cJSON_ArrayForEach(section, cJSON_GetObjectItem(view, "sections"))
        {
            bool titled = false;
            add_cards(items, &count, cJSON_GetObjectItem(section, "cards"), &titled);
        }
        const cJSON *card;
        cJSON_ArrayForEach(card, cJSON_GetObjectItem(view, "cards"))
        {
            bool titled = false;
            const cJSON *entities = cJSON_GetObjectItem(card, "entities");
            if (cJSON_IsArray(entities)) {
                const char *title = str_of(card, "title");
                if (title) {
                    ha_item_t *it = add_item(items, &count);
                    if (it) {
                        it->type = HA_ITEM_HEADING;
                        copy_str(it->name, sizeof(it->name), title);
                    }
                }
                const cJSON *e;
                cJSON_ArrayForEach(e, entities)
                {
                    const char *id = cJSON_IsString(e) ? e->valuestring : str_of(e, "entity");
                    if (id && supported_entity(id)) {
                        ha_item_t *it = add_item(items, &count);
                        if (it) {
                            it->type = HA_ITEM_ENTITY;
                            it->kind = kind_of(id);
                            copy_str(it->entity_id, sizeof(it->entity_id), id);
                            if (!cJSON_IsString(e)) {
                                copy_str(it->name, sizeof(it->name), str_of(e, "name"));
                                copy_str(it->card_icon, sizeof(it->card_icon), str_of(e, "icon"));
                            }
                        }
                    }
                }
            } else {
                add_card(items, &count, card, &titled, 1);
            }
        }
    }
    return count;
}

/* ----------------------------------------------------------------------------------------
 * Live state (subscribe_entities: compressed state "s", attributes "a")
 * ------------------------------------------------------------------------------------- */

static void apply_attrs(ha_item_t *it, const cJSON *attrs)
{
    if (!cJSON_IsObject(attrs)) {
        return;
    }
    const cJSON *v;
    if ((v = cJSON_GetObjectItem(attrs, "friendly_name")) && cJSON_IsString(v)) {
        copy_str(it->friendly, sizeof(it->friendly), v->valuestring);
    }
    if ((v = cJSON_GetObjectItem(attrs, "unit_of_measurement")) && cJSON_IsString(v)) {
        copy_str(it->unit, sizeof(it->unit), v->valuestring);
    }
    if ((v = cJSON_GetObjectItem(attrs, "device_class")) && cJSON_IsString(v)) {
        copy_str(it->device_class, sizeof(it->device_class), v->valuestring);
    }
    if ((v = cJSON_GetObjectItem(attrs, "icon")) && cJSON_IsString(v)) {
        copy_str(it->entity_icon, sizeof(it->entity_icon), v->valuestring);
    }
    v = cJSON_GetObjectItem(attrs, "brightness");
    if (cJSON_IsNumber(v)) {
        it->brightness = v->valueint;
    } else if (v && cJSON_IsNull(v)) {
        it->brightness = 0;
    }
}

static void apply_state(ha_item_t *it, const cJSON *st)
{
    const cJSON *s = cJSON_GetObjectItem(st, "s");
    if (cJSON_IsString(s)) {
        copy_str(it->state, sizeof(it->state), s->valuestring);
        it->has_state = true;
    }
    apply_attrs(it, cJSON_GetObjectItem(st, "a"));
}

static void handle_entities_event(const cJSON *event)
{
    int changed[HA_MAX_ITEMS];
    int nchanged = 0;

    ha_lock();
    for (int i = 0; i < s_count; i++) {
        ha_item_t *it = &s_items[i];
        if (it->type != HA_ITEM_ENTITY) {
            continue;
        }
        bool touched = false;
        const cJSON *add = cJSON_GetObjectItem(cJSON_GetObjectItem(event, "a"), it->entity_id);
        if (add) {
            apply_state(it, add);
            touched = true;
        }
        const cJSON *chg = cJSON_GetObjectItem(cJSON_GetObjectItem(event, "c"), it->entity_id);
        if (chg) {
            const cJSON *plus = cJSON_GetObjectItem(chg, "+");
            if (plus) {
                apply_state(it, plus);
            }
            const cJSON *minus = cJSON_GetObjectItem(cJSON_GetObjectItem(chg, "-"), "a");
            const cJSON *key;
            cJSON_ArrayForEach(key, minus)
            {
                if (cJSON_IsString(key) && !strcmp(key->valuestring, "brightness")) {
                    it->brightness = 0;
                }
            }
            touched = true;
        }
        const cJSON *removed;
        cJSON_ArrayForEach(removed, cJSON_GetObjectItem(event, "r"))
        {
            if (cJSON_IsString(removed) && !strcmp(removed->valuestring, it->entity_id)) {
                it->has_state = false;
                copy_str(it->state, sizeof(it->state), "unavailable");
                touched = true;
            }
        }
        if (touched) {
            changed[nchanged++] = i;
        }
    }
    ha_unlock();

    for (int i = 0; i < nchanged && s_cb.on_item; i++) {
        s_cb.on_item(changed[i]);
    }
}

/* ----------------------------------------------------------------------------------------
 * Service calls
 * ------------------------------------------------------------------------------------- */

static void send_call(const ha_cmd_t *cmd)
{
    char entity[HA_ID_LEN];
    ha_lock();
    const ha_item_t *it = ha_item(cmd->index);
    if (!it || it->type != HA_ITEM_ENTITY) {
        ha_unlock();
        return;
    }
    copy_str(entity, sizeof(entity), it->entity_id);
    ha_unlock();

    char domain[32];
    const char *dot = strchr(entity, '.');
    snprintf(domain, sizeof(domain), "%.*s", (int)(dot ? dot - entity : 0), entity);

    const char *service = "toggle";
    switch (cmd->action) {
    case HA_ACT_TOGGLE: service = "toggle"; break;
    case HA_ACT_TURN_ON:
    case HA_ACT_BRIGHTNESS: service = "turn_on"; break;
    case HA_ACT_TURN_OFF: service = "turn_off"; break;
    case HA_ACT_RUN: service = !strcmp(domain, "button") ? "press" : "turn_on"; break;
    case HA_ACT_VACUUM_START: service = "start"; break;
    case HA_ACT_VACUUM_PAUSE: service = "pause"; break;
    case HA_ACT_VACUUM_HOME: service = "return_to_base"; break;
    }

    cJSON *msg = cJSON_CreateObject();
    cJSON_AddNumberToObject(msg, "id", s_next_id++);
    cJSON_AddStringToObject(msg, "type", "call_service");
    cJSON_AddStringToObject(msg, "domain", domain);
    cJSON_AddStringToObject(msg, "service", service);
    cJSON *target = cJSON_AddObjectToObject(msg, "target");
    cJSON_AddStringToObject(target, "entity_id", entity);
    if (cmd->action == HA_ACT_BRIGHTNESS) {
        cJSON *data = cJSON_AddObjectToObject(msg, "service_data");
        cJSON_AddNumberToObject(data, "brightness_pct", cmd->value);
    }
    ESP_LOGI(TAG, "call %s.%s %s", domain, service, entity);
    ws_send_obj(msg);
}

void ha_call(int index, ha_action_t action, int value)
{
    // Optimistic update: the confirmation from HA arrives a moment later.
    bool notify = false;
    ha_lock();
    ha_item_t *it = (ha_item_t *)ha_item(index);
    if (it && it->has_state) {
        if (action == HA_ACT_TOGGLE && (!strcmp(it->state, "on") || !strcmp(it->state, "off"))) {
            copy_str(it->state, sizeof(it->state), strcmp(it->state, "on") ? "on" : "off");
            notify = true;
        } else if (action == HA_ACT_BRIGHTNESS) {
            copy_str(it->state, sizeof(it->state), "on");
            it->brightness = value * 255 / 100;
            notify = true;
        }
    }
    ha_unlock();
    if (notify && s_cb.on_item) {
        s_cb.on_item(index);
    }
    ha_cmd_t cmd = {.index = index, .action = action, .value = value};
    if (s_cmds && xQueueSend(s_cmds, &cmd, 0) != pdTRUE) {
        ESP_LOGW(TAG, "command queue full");
    }
}

/* ----------------------------------------------------------------------------------------
 * Session
 * ------------------------------------------------------------------------------------- */

static bool parse_url(char *host, size_t host_len, int *port)
{
    const char *p = strstr(SECRET_HA_URL, "://");
    p = p ? p + 3 : SECRET_HA_URL;
    const char *colon = strchr(p, ':');
    const char *slash = strchr(p, '/');
    size_t len = colon ? (size_t)(colon - p) : slash ? (size_t)(slash - p) : strlen(p);
    if (len == 0 || len >= host_len) {
        return false;
    }
    memcpy(host, p, len);
    host[len] = '\0';
    *port = colon ? atoi(colon + 1) : 8123;
    return true;
}

static bool authenticate(void)
{
    // HA greets with auth_required and then expects the token. The greeting often arrives in
    // the same packet as the handshake and stays in the ws transport's internal buffer, which
    // the socket poll inside esp_transport_read doesn't see: waiting for it can hang until HA
    // drops us (10 s without auth). So send the token right away and skip the greeting.
    int n;
    cJSON *auth = cJSON_CreateObject();
    cJSON_AddStringToObject(auth, "type", "auth");
    cJSON_AddStringToObject(auth, "access_token", SECRET_HA_TOKEN);
    if (!ws_send_obj(auth)) {
        return false;
    }
    int64_t end = esp_timer_get_time() + 10LL * 1000 * 1000;
    do {
        n = ws_recv(1000);
    } while ((n == 0 || strstr(s_rx, "auth_required")) && n >= 0 && esp_timer_get_time() < end);
    if (n <= 0) {
        set_status(HA_ERROR, "Home Assistant no respondió");
        return false;
    }
    if (!strstr(s_rx, "\"auth_ok\"")) {
        set_status(HA_ERROR, "Token de Home Assistant inválido");
        return false;
    }
    return true;
}

static bool load_dashboard(void)
{
    cJSON *req = cJSON_CreateObject();
    cJSON_AddNumberToObject(req, "id", ID_CONFIG);
    cJSON_AddStringToObject(req, "type", "lovelace/config");
    cJSON_AddStringToObject(req, "url_path", HA_DASHBOARD);
    if (!ws_send_obj(req)) {
        return false;
    }
    cJSON *res = wait_result(ID_CONFIG, 10000);
    if (!res) {
        return false;
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItem(res, "success"))) {
        ESP_LOGW(TAG, "lovelace/config failed: %s", s_rx);
        cJSON_Delete(res);
        set_status(HA_ERROR, "No encontré el dashboard «" HA_DASHBOARD "»");
        return false;
    }

    ha_item_t *items = heap_caps_calloc(HA_MAX_ITEMS, sizeof(ha_item_t), MALLOC_CAP_SPIRAM);
    if (!items) {
        cJSON_Delete(res);
        return false;
    }
    int count = parse_dashboard(cJSON_GetObjectItem(res, "result"), items);
    cJSON_Delete(res);

    ha_lock();
    memcpy(s_items, items, sizeof(ha_item_t) * HA_MAX_ITEMS);
    s_count = count;
    ha_unlock();
    free(items);
    ESP_LOGI(TAG, "dashboard: %d items", count);
    if (s_cb.on_layout) {
        s_cb.on_layout();
    }
    return true;
}

static bool subscribe(void)
{
    cJSON *req = cJSON_CreateObject();
    cJSON_AddNumberToObject(req, "id", ID_SUBSCRIBE);
    cJSON_AddStringToObject(req, "type", "subscribe_entities");
    cJSON *ids = cJSON_AddArrayToObject(req, "entity_ids");
    ha_lock();
    for (int i = 0; i < s_count; i++) {
        if (s_items[i].type == HA_ITEM_ENTITY) {
            cJSON_AddItemToArray(ids, cJSON_CreateString(s_items[i].entity_id));
        }
    }
    ha_unlock();
    if (!ws_send_obj(req)) {
        return false;
    }
    // Dashboard edits fire "lovelace_updated"; on it we reconnect to pick up the new layout.
    char ev[96];
    snprintf(ev, sizeof(ev), "{\"id\":%d,\"type\":\"subscribe_events\",\"event_type\":\"lovelace_updated\"}",
             ID_LOVELACE);
    return ws_send(ev);
}

// True when a lovelace_updated event is about our dashboard (no url_path means the default one).
static bool is_our_dashboard_update(const cJSON *event)
{
    const char *url = str_of(cJSON_GetObjectItem(event, "data"), "url_path");
    return url ? !strcmp(url, HA_DASHBOARD) : !strcmp(HA_DASHBOARD, "lovelace");
}

// Returns true when the session ended because the dashboard changed (reload right away).
static bool run_session(void)
{
    bool reload = false;
    char host[64];
    int port;
    if (!parse_url(host, sizeof(host), &port)) {
        set_status(HA_ERROR, "SECRET_HA_URL inválida");
        vTaskDelay(portMAX_DELAY);
    }

    set_status(HA_CONNECTING, NULL);
    esp_transport_handle_t tcp = esp_transport_tcp_init();
    s_ws = esp_transport_ws_init(tcp);
    esp_transport_ws_set_path(s_ws, "/api/websocket");

    if (esp_transport_connect(s_ws, host, port, 10000) < 0) {
        set_status(HA_ERROR, "No me pude conectar a Home Assistant");
        goto out;
    }
    s_rx[0] = '\0';
    if (!authenticate() || !load_dashboard() || !subscribe()) {
        goto out;
    }
    set_status(HA_CONNECTED, NULL);


    int64_t last_ping = esp_timer_get_time();
    xQueueReset(s_cmds);
    for (;;) {
        ha_cmd_t cmd;
        while (xQueueReceive(s_cmds, &cmd, 0) == pdTRUE) {
            send_call(&cmd);
        }
        if (esp_timer_get_time() - last_ping > PING_EVERY_US) {
            char ping[48];
            snprintf(ping, sizeof(ping), "{\"id\":%d,\"type\":\"ping\"}", s_next_id++);
            if (!ws_send(ping)) {
                break;
            }
            last_ping = esp_timer_get_time();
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
        const cJSON *id = cJSON_GetObjectItem(msg, "id");
        if (type && !strcmp(type, "event") && cJSON_IsNumber(id) && id->valueint == ID_SUBSCRIBE) {
            handle_entities_event(cJSON_GetObjectItem(msg, "event"));
        } else if (type && !strcmp(type, "event") && cJSON_IsNumber(id) && id->valueint == ID_LOVELACE &&
                   is_our_dashboard_update(cJSON_GetObjectItem(msg, "event"))) {
            ESP_LOGI(TAG, "dashboard changed, reloading");
            reload = true;
        } else if (type && !strcmp(type, "result") && !cJSON_IsTrue(cJSON_GetObjectItem(msg, "success"))) {
            ESP_LOGW(TAG, "request %d failed: %.200s", cJSON_IsNumber(id) ? id->valueint : -1, s_rx);
        }
        cJSON_Delete(msg);
        if (reload) {
            break;
        }
    }
    if (!reload) {
        set_status(HA_ERROR, "Se cortó la conexión con Home Assistant");
    }

out:
    esp_transport_close(s_ws);
    esp_transport_destroy(s_ws);  // also destroys the parent tcp transport
    s_ws = NULL;
    return reload;
}

static void ha_task(void *arg)
{
    for (;;) {
        if (!net_is_connected()) {
            set_status(HA_OFFLINE, NULL);
            while (!net_is_connected()) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
        if (!run_session()) {
            vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
        }
    }
}

esp_err_t ha_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_cmds = xQueueCreate(8, sizeof(ha_cmd_t));
    s_items = heap_caps_calloc(HA_MAX_ITEMS, sizeof(ha_item_t), MALLOC_CAP_SPIRAM);
    s_rx = heap_caps_malloc(RX_BUF_SIZE, MALLOC_CAP_SPIRAM);
    return s_lock && s_cmds && s_items && s_rx ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t ha_start(const ha_callbacks_t *cb)
{
    s_cb = *cb;
    if (xTaskCreatePinnedToCoreWithCaps(ha_task, "ha", 8192, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
