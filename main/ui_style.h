#pragma once
// Palette and fonts shared by the panel's screens.

#include "lvgl.h"

LV_FONT_DECLARE(font_es_16);
LV_FONT_DECLARE(font_es_20);
LV_FONT_DECLARE(font_es_28);
LV_FONT_DECLARE(font_es_40);

#define COLOR_BG      lv_color_hex(0x0E1116)
#define COLOR_CARD    lv_color_hex(0x171C24)
#define COLOR_BORDER  lv_color_hex(0x262E3B)
#define COLOR_TEXT    lv_color_hex(0xE6EAF0)
#define COLOR_MUTED   lv_color_hex(0x8B95A5)
#define COLOR_IDLE    lv_color_hex(0x334155)
#define COLOR_LISTEN  lv_color_hex(0x22C55E)
#define COLOR_THINK   lv_color_hex(0xF59E0B)
#define COLOR_SPEAK   lv_color_hex(0x3B82F6)
#define COLOR_ERROR   lv_color_hex(0xF87171)
#define COLOR_OK      lv_color_hex(0x4ADE80)

LV_FONT_DECLARE(font_mdi_24);
LV_FONT_DECLARE(font_mdi_36);

// Home tiles
#define COLOR_LIGHT_ON  lv_color_hex(0xF5B942)
#define COLOR_SWITCH_ON lv_color_hex(0x60A5FA)
#define COLOR_VACUUM_ON lv_color_hex(0x34D399)
