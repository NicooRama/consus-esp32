#pragma once
// "Casa" screen: tiles for the entities of the Home Assistant dashboard (see ha.h).

#include "ha.h"
#include "lvgl.h"

// Builds the screen (call with the LVGL lock held). on_back returns to the Consus screen.
lv_obj_t *ui_home_create(void (*on_back)(void));

// Writes the UTF-8 for an mdi icon ("mdi:lightbulb" or "lightbulb") into out (>= 5 bytes).
// Returns false when the icon isn't in the panel's icon font.
bool ui_mdi_glyph(const char *name, char out[5]);

// HA callbacks: thread-safe, they take the LVGL lock.
void ui_home_on_layout(void);
void ui_home_on_item(int index);
void ui_home_on_status(ha_status_t status, const char *detail);
