#pragma once
// Home Assistant client: reads a Lovelace dashboard over the WebSocket API, keeps the state of
// its entities live (subscribe_entities) and calls services. The dashboard is edited in HA,
// so changing what the panel shows needs no reflash.

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define HA_DASHBOARD     "main-dashboard"  // url_path of the Lovelace dashboard to mirror
#define HA_MAX_ITEMS     64
#define HA_ID_LEN        64
#define HA_NAME_LEN      48
#define HA_STATE_LEN     32

typedef enum {
    HA_ITEM_HEADING,  // section title
    HA_ITEM_ENTITY,
} ha_item_type_t;

typedef enum {
    HA_KIND_LIGHT,
    HA_KIND_SWITCH,  // switch, fan, input_boolean: toggle
    HA_KIND_SCENE,   // scene, script, button: run
    HA_KIND_VACUUM,
    HA_KIND_SENSOR,  // sensor, binary_sensor and anything else: read-only
} ha_kind_t;

typedef struct {
    ha_item_type_t type;
    bool room;                   // heading alone in its section: a room title
    ha_kind_t kind;
    char entity_id[HA_ID_LEN];
    char name[HA_NAME_LEN];      // name set on the card, may be empty
    char friendly[HA_NAME_LEN];  // friendly_name from HA
    char card_icon[32];          // "mdi:..." from the card, may be empty
    bool hide_state;
    // Live state (entities only)
    bool has_state;
    char state[HA_STATE_LEN];    // raw HA state, e.g. "on", "docked", "23.5"
    char unit[12];
    char device_class[24];
    char entity_icon[32];        // "icon" attribute, may be empty
    int brightness;              // 0..255, -1 when the entity has none
} ha_item_t;

typedef enum {
    HA_OFFLINE,      // no WiFi yet
    HA_CONNECTING,
    HA_CONNECTED,
    HA_ERROR,        // detail says why; it retries on its own
} ha_status_t;

typedef struct {
    void (*on_layout)(void);                 // the item list was (re)built
    void (*on_item)(int index);              // an item's live state changed
    void (*on_status)(ha_status_t status, const char *detail);
} ha_callbacks_t;

typedef enum {
    HA_ACT_TOGGLE,
    HA_ACT_TURN_ON,
    HA_ACT_TURN_OFF,
    HA_ACT_BRIGHTNESS,   // value: 1..100 %
    HA_ACT_RUN,          // scene / script / button
    HA_ACT_VACUUM_START,
    HA_ACT_VACUUM_PAUSE,
    HA_ACT_VACUUM_HOME,
} ha_action_t;

// ha_init allocates the (empty) model: call it before the UI reads it. ha_start connects.
esp_err_t ha_init(void);
esp_err_t ha_start(const ha_callbacks_t *cb);

// The model is written by the HA task: hold the lock while reading it.
void ha_lock(void);
void ha_unlock(void);
int ha_item_count(void);
const ha_item_t *ha_item(int index);

// Queues a service call; safe from any task (the UI calls it from LVGL events).
// Also updates the local state optimistically so the tile reacts at once.
void ha_call(int index, ha_action_t action, int value);
