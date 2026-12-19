#pragma once
// Renders consus-ai's UI blocks (the `ui_blocks` SSE event) as LVGL widgets, the same two
// components the Android app draws:
//   card      {title, description?, icon?, items: [blocks]}
//   card-row  {title, description?, icon?}
// Unknown components are skipped. Icons are image URLs: the backend's /chat/thumb turns them
// into raw RGB565A8 thumbnails, fetched in the background after the widgets are shown.

#include "cJSON.h"
#include "lvgl.h"

// Starts the thumbnail task. Call once.
void ui_blocks_init(void);

// Replaces the content of `parent` with the blocks (LVGL lock held). NULL/empty clears it.
void ui_blocks_render(lv_obj_t *parent, const cJSON *blocks);
