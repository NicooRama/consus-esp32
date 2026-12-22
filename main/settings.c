#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "secrets.h"

static const char *TAG = "settings";
static const char *NS = "consus";

static char s_session_id[32];

esp_err_t settings_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // The factory firmware left its own NVS layout behind; start clean.
        ESP_LOGW(TAG, "NVS incompatible, erasing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_session_id, sizeof(s_session_id), "esp32-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return ESP_OK;
}

void settings_get_wifi(char ssid[SETTINGS_SSID_MAX], char pass[SETTINGS_PASS_MAX])
{
    strlcpy(ssid, SECRET_WIFI_SSID, SETTINGS_SSID_MAX);
    strlcpy(pass, SECRET_WIFI_PASS, SETTINGS_PASS_MAX);

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    char saved_ssid[SETTINGS_SSID_MAX];
    char saved_pass[SETTINGS_PASS_MAX];
    size_t ssid_len = sizeof(saved_ssid);
    size_t pass_len = sizeof(saved_pass);
    if (nvs_get_str(h, "ssid", saved_ssid, &ssid_len) == ESP_OK && saved_ssid[0]) {
        if (nvs_get_str(h, "pass", saved_pass, &pass_len) != ESP_OK) {
            saved_pass[0] = '\0';
        }
        strlcpy(ssid, saved_ssid, SETTINGS_SSID_MAX);
        strlcpy(pass, saved_pass, SETTINGS_PASS_MAX);
    }
    nvs_close(h);
}

esp_err_t settings_set_wifi(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(h, "pass", pass ? pass : "");
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

const char *settings_session_id(void)
{
    return s_session_id;
}

#define DEFAULT_VOLUME 80

int settings_get_volume(void)
{
    nvs_handle_t h;
    uint8_t v = DEFAULT_VOLUME;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "volume", &v);
        nvs_close(h);
    }
    return v > 100 ? 100 : v;
}

esp_err_t settings_set_volume(int volume)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "volume", (uint8_t)(volume < 0 ? 0 : volume > 100 ? 100 : volume));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

static int clamp_bright(int b)
{
    return b < SETTINGS_BRIGHT_MIN ? SETTINGS_BRIGHT_MIN : b > 100 ? 100 : b;
}

int settings_get_brightness(void)
{
    nvs_handle_t h;
    uint8_t b = 100;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "bright", &b);
        nvs_close(h);
    }
    return clamp_bright(b);
}

esp_err_t settings_set_brightness(int brightness)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "bright", (uint8_t)clamp_bright(brightness));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

#define DEFAULT_WAKE_THRESHOLD 50

static int clamp_wake(int t)
{
    return t < SETTINGS_WAKE_MIN ? SETTINGS_WAKE_MIN : t > SETTINGS_WAKE_MAX ? SETTINGS_WAKE_MAX : t;
}

int settings_get_wake_threshold(void)
{
    nvs_handle_t h;
    uint8_t t = DEFAULT_WAKE_THRESHOLD;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "wake_thr", &t);
        nvs_close(h);
    }
    return clamp_wake(t);
}

esp_err_t settings_set_wake_threshold(int threshold)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "wake_thr", (uint8_t)clamp_wake(threshold));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
