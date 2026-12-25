#pragma once

#include "cJSON.h"
#include "backend.h"
#include "net.h"
#include "voice.h"

// Builds both screens. Call once, after lvgl_port_init.
void ui_init(void);

// Thread-safe: each takes the LVGL lock, so they can be called from any task.
void ui_set_voice_state(voice_state_t state);
void ui_set_reply(const char *markdown);
// Streaming answer: clear, then text as it arrives, plus the cards (cJSON array of blocks).
void ui_reply_begin(void);
void ui_reply_append(const char *token);
void ui_set_blocks(const cJSON *blocks);
// What the agent is doing while thinking ("Buscando en stockear…").
void ui_set_phase(const char *text);
void ui_set_error(const char *message);
void ui_set_level(int level_0_100);
void ui_set_net(net_state_t state, const char *ssid, const char *detail);
// consus-ai health dot next to the title (green / amber / red); tap it for the reason.
void ui_set_health(backend_health_t health, const char *detail);

// Backlight 10-100 % through the IO expander's PWM (its duty is inverted: 0 = full brightness).
void ui_apply_brightness(int brightness);

// Markdown -> plain text for a label (headings, bullets, bold, code marks). Caller frees.
char *ui_markdown_to_plain(const char *md);
