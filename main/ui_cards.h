#pragma once
// Lovelace cards of the panel-esp32 dashboard, drawn with LVGL the way consus-ha draws them:
// tile (with features), entities, glance, heading, button, entity/sensor, gauge, markdown,
// history-graph, stacks/grid and conditional. Call everything with the LVGL lock held.

#include <stdbool.h>

#include "cJSON.h"
#include "lvgl.h"

#define UI_ROW_H   56  // a grid row of a "sections" view, as in Home Assistant
#define UI_ROW_GAP 8

// Size of a card in its section's 12-column grid (consus-ha cardGridSize()).
// cols 0 = full width, rows 0 = auto (height of the content), start 0 = auto-placed.
void ui_card_size(const cJSON *card, int *cols, int *rows, int *start);

// Draws a card into parent. height_px > 0 fixes its height (grid cell); 0 = its content.
// Reads the HA model: hold ha_lock().
lv_obj_t *ui_card_create(lv_obj_t *parent, const cJSON *card, int height_px);

// Forget all cards (before lv_obj_clean of their parents).
void ui_cards_clear(void);
// Live updates (take ha_lock themselves).
void ui_cards_refresh_entity(int entity);
void ui_cards_refresh_data(void);

// Small helpers shared with the detail popup.
// Cuts the label to one line with "…" (LONG_DOT alone wraps when the height is automatic).
void ui_kit_one_line(lv_obj_t *label);
lv_obj_t *ui_kit_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
lv_obj_t *ui_kit_icon(lv_obj_t *parent, const lv_font_t *font, const char *mdi_name, lv_color_t color);
lv_obj_t *ui_kit_round_button(lv_obj_t *parent, const char *mdi_name, int size, lv_event_cb_t cb, void *user);
lv_obj_t *ui_kit_chip(lv_obj_t *parent, const char *mdi_name, const char *text, lv_event_cb_t cb, void *user);
void ui_kit_chip_set(lv_obj_t *chip, bool selected, lv_color_t color);
lv_obj_t *ui_kit_slider(lv_obj_t *parent, int min, int max, lv_color_t color, lv_event_cb_t released, void *user);
lv_obj_t *ui_kit_switch(lv_obj_t *parent, lv_event_cb_t changed, void *user);
void ui_kit_switch_set(lv_obj_t *sw, bool on, lv_color_t color);
// Line chart of hourly values (oldest first) with the y range fit to them.
void ui_kit_chart_set(lv_obj_t *chart, lv_chart_series_t *ser, const float *pts, int n);
