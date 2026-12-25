#pragma once
// How an entity looks and acts on the panel: icon, color, state text and the main action per
// domain. Mirrors consus-ha (src/ha/domains.ts, src/lib/format.ts) so a card looks and behaves
// on the panel as it does in consus-ha.

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "ha.h"
#include "lvgl.h"

bool ui_ent_active(const ha_entity_t *e);
bool ui_ent_unavailable(const ha_entity_t *e);
bool ui_ent_toggleable(const ha_entity_t *e);   // has an on/off switch
bool ui_ent_runnable(const ha_entity_t *e);     // scene, script, button: "Activar"/"Presionar"
lv_color_t ui_ent_color(const ha_entity_t *e);  // accent when active
const char *ui_ent_name(const ha_entity_t *e, const char *override);
// Glyph (UTF-8) of the card icon override, the entity's icon or its domain/state icon.
void ui_ent_glyph(const ha_entity_t *e, const char *override, char out[5]);
void ui_ent_state_text(const ha_entity_t *e, char *out, size_t size);
// Big value + unit for sensor-like cards ("23,5" + "°C").
void ui_ent_value(const ha_entity_t *e, char *value, size_t vsize, char *unit, size_t usize);
// "23,5" with a decimal comma, at most `decimals` decimals, no trailing zeros.
void ui_fmt_num(float v, int decimals, char *out, size_t size);
const char *ui_hvac_label(const char *mode);
const char *ui_hvac_icon(const char *mode);

// The entity's main action (consus-ha primaryAction): toggle, activate, open/close…
// Returns false when it has none (the caller opens the detail instead).
bool ui_ent_primary(int index);

// Runs a Lovelace action object (tap_action…) for a card about `entity` (-1 = none).
// NULL or "default" runs `fallback`: "more-info", "toggle" or "primary".
void ui_run_action(const cJSON *action, int entity, const char *fallback);

// Set by the Casa screen: opens the detail of an entity / navigates to a view path.
void ui_entity_set_handlers(void (*more_info)(int entity), void (*navigate)(const char *path));
