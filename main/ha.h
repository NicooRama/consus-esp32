#pragma once
// Home client through consus-ha (Consus Home). Its nginx proxies Home Assistant's WebSocket API
// at <consus-ha>/api/websocket, so this speaks HA's protocol against consus-ha's address.
//
// It mirrors the HA_DASHBOARD dashboard (designed in consus-ha → Paneles), keeps the state of
// every entity it shows live (subscribe_entities) and calls services. Like consus-ha, the IR air
// conditioners created there (input_select/input_number helpers + a "consus_ac_*" automation)
// appear as climate.* entities, and their climate.* calls are translated to those helpers.
// Editing the dashboard in consus-ha reloads the panel: no reflash needed.

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"

#define HA_DASHBOARD      "panel-esp32"  // url_path of the dashboard to mirror
#define HA_MAX_ENTITIES   128
#define HA_ID_LEN         64
#define HA_NAME_LEN       64
#define HA_STATE_LEN      40
#define HA_MAX_OPTIONS    8
#define HA_OPTION_LEN     32
#define HA_HISTORY_POINTS 48

typedef struct {
    char id[HA_ID_LEN];
    char domain[24];
    bool exists;                 // HA knows it (or it's a consus-ha IR climate)
    bool has_state;              // first state received
    bool virtual_ac;             // consus-ha IR climate built from helpers
    char state[HA_STATE_LEN];    // raw HA state: "on", "cool", "23.5"…
    char name[HA_NAME_LEN];      // friendly_name (HA prefixes the device name)
    char reg_name[HA_NAME_LEN];  // name the user set in the entity registry, empty = none
    char icon[40];               // "mdi:…" attribute, may be empty
    char unit[16];
    char device_class[24];
    int brightness;              // light 0-255, -1 = none
    int position;                // cover current_position 0-100, -1 = none
    int percentage;              // fan 0-100, -1 = none
    float volume;                // media_player 0-1, <0 = none
    float temp_current;          // climate current_temperature, NAN = none
    float temp_target;           // climate temperature, NAN = none
    float humidity;              // climate current_humidity, NAN = none
    float min, max, step;        // climate temps / number range, NAN = none
    char fan_mode[HA_OPTION_LEN];
    // hvac_modes (climate) or options (select/input_select)
    char options[HA_MAX_OPTIONS][HA_OPTION_LEN];
    int n_options;
    char fan_modes[HA_MAX_OPTIONS][HA_OPTION_LEN];
    int n_fan_modes;
    char media_title[64];
    char media_artist[48];
    bool color_temp;             // light supports color temperature
    bool dimmable;               // light supports brightness
} ha_entity_t;

typedef enum {
    HA_OFFLINE,      // no WiFi yet
    HA_CONNECTING,
    HA_CONNECTED,
    HA_ERROR,        // detail says why; it retries on its own
} ha_status_t;

typedef struct {
    void (*on_layout)(void);       // a new dashboard was loaded (ha_dashboard changed)
    void (*on_entity)(int index);  // an entity's state changed
    void (*on_data)(void);         // template results or history arrived
    void (*on_status)(ha_status_t status, const char *detail);
} ha_callbacks_t;

// ha_init allocates the (empty) model: call it before the UI reads it. ha_start connects.
esp_err_t ha_init(void);
esp_err_t ha_start(const ha_callbacks_t *cb);

// The model is written by the HA task: hold the lock while reading it. Never take the LVGL
// lock while holding this one (the UI takes LVGL first, then this).
void ha_lock(void);
void ha_unlock(void);

// Lovelace config of HA_DASHBOARD ({"views": [...]}), NULL before the first load.
const cJSON *ha_dashboard(void);
// True once the first state snapshot arrived: an entity that still doesn't exist, doesn't.
bool ha_loaded(void);
int ha_entity_find(const char *entity_id);  // index, or -1 when the dashboard doesn't use it
const ha_entity_t *ha_entity(int index);
// Rendered result of a markdown template used by the dashboard, NULL until HA answers.
const char *ha_template(const char *tpl);
// Hourly means for the last hours (oldest first) into out; returns how many, 0 = none yet.
int ha_history(const char *entity_id, float *out, int max);
// Asks for an entity's history (e.g. a popup opened): on_data fires when it arrives.
void ha_want_history(const char *entity_id);

// Service calls: safe from any task (the UI calls them from LVGL events). They update the local
// state optimistically so the screen reacts at once. `data` (may be NULL) is taken over.
void ha_call(const char *entity_id, const char *service, cJSON *data);
// A Lovelace "perform-action"/"call-service" tap action (perform_action/service, target, data).
// `entity_id` is the card's entity, used when the action has no target.
void ha_perform(const cJSON *action, const char *entity_id);
