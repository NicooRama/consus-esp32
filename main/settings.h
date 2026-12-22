#pragma once

#include <stddef.h>
#include "esp_err.h"

#define SETTINGS_SSID_MAX 33  // 32 + NUL (802.11 limit)
#define SETTINGS_PASS_MAX 65  // 64 + NUL (WPA2 limit)

esp_err_t settings_init(void);

// WiFi saved from the settings screen; falls back to secrets.h when nothing was saved.
void settings_get_wifi(char ssid[SETTINGS_SSID_MAX], char pass[SETTINGS_PASS_MAX]);
esp_err_t settings_set_wifi(const char *ssid, const char *pass);

// Speaker volume 0-100, persisted across reboots.
int settings_get_volume(void);
esp_err_t settings_set_volume(int volume);

// Screen backlight 10-100 %, persisted. Never fully off so the screen can't be lost.
#define SETTINGS_BRIGHT_MIN 10
int settings_get_brightness(void);
esp_err_t settings_set_brightness(int brightness);

// Wake-word ("Jarvis") detection threshold in hundredths, 40-95 (0.40-0.95). Higher = fewer false wakes.
#define SETTINGS_WAKE_MIN 40
#define SETTINGS_WAKE_MAX 95
int settings_get_wake_threshold(void);
esp_err_t settings_set_wake_threshold(int threshold);

// Stable per-device conversation id for the backend, e.g. "esp32-14c19f54be10".
const char *settings_session_id(void);
