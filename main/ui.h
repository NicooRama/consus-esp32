#pragma once

#include "net.h"
#include "voice.h"

// Builds both screens. Call once, after lvgl_port_init.
void ui_init(void);

// Thread-safe: each takes the LVGL lock, so they can be called from any task.
void ui_set_voice_state(voice_state_t state);
void ui_set_reply(const char *markdown);
void ui_set_error(const char *message);
void ui_set_level(int level_0_100);
void ui_set_net(net_state_t state, const char *ssid, const char *detail);
