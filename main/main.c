// Consus voice panel: Waveshare ESP32-S3-Touch-LCD-4.3C as a voice client for consus-ai.
//
// "Jarvis" (ESP-SR WakeNet) -> record until silence -> POST /chat (WAV) -> show the answer
// -> POST /chat/tts -> stream the spoken answer to the speaker.

#include "audio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cJSON.h"
#include "gt911.h"
#include "ha.h"
#include "health.h"
#include "i2c.h"
#include "io_extension.h"
#include "lvgl_port.h"
#include "net.h"
#include "rgb_lcd_port.h"
#include "settings.h"
#include "ui.h"
#include "ui_home.h"
#include "voice.h"

static const char *TAG = "main";

static void log_ram(const char *stage)
{
    ESP_LOGI(TAG, "RAM after %-6s internal free %3u KB (largest %3u KB), PSRAM free %4u KB", stage,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

static void on_voice_state(voice_state_t state)
{
    ui_set_voice_state(state);
}

// A failed request is a good moment to re-check consus-ai, so the health pill updates now.
static void on_voice_error(const char *message)
{
    ui_set_error(message);
    health_check_now();
}

// Internal RAM is scarce: keep parsed JSON (backend replies, HA messages) in PSRAM.
static void *json_malloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

void app_main(void)
{
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);

    ESP_ERROR_CHECK(settings_init());
    ESP_LOGI(TAG, "session id: %s", settings_session_id());

    ESP_ERROR_CHECK(ha_init());

    // Display and touch first, so the user sees something while the rest starts.
    DEV_I2C_Init();
    IO_EXTENSION_Init();
    waveshare_rgb_lcd_bl_off();
    esp_lcd_touch_handle_t touch = touch_gt911_init(DEV_I2C_Get_Bus_Device());
    esp_lcd_panel_handle_t panel = waveshare_esp32_s3_rgb_lcd_init();
    ESP_ERROR_CHECK(lvgl_port_init(panel, touch));
    if (lvgl_port_lock(-1)) {
        ui_init();
        lvgl_port_unlock();
    }
    waveshare_rgb_lcd_bl_on();
    ui_apply_brightness(settings_get_brightness());
    log_ram("ui");

    ESP_ERROR_CHECK(audio_init());
    log_ram("audio");
    ESP_ERROR_CHECK(net_init(ui_set_net));
    log_ram("wifi");

    const voice_callbacks_t callbacks = {
        .on_state = on_voice_state,
        .on_reply_begin = ui_reply_begin,
        .on_phase = ui_set_phase,
        .on_token = ui_reply_append,
        .on_blocks = ui_set_blocks,
        .on_reply = ui_set_reply,
        .on_error = on_voice_error,
        .on_level = ui_set_level,
    };
    esp_err_t err = voice_init(&callbacks);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "voice init failed: %s", esp_err_to_name(err));
        ui_set_error("No se pudo iniciar el reconocimiento de voz");
    }

    log_ram("voice");

    const ha_callbacks_t ha_cb = {
        .on_layout = ui_home_on_layout,
        .on_entity = ui_home_on_entity,
        .on_data = ui_home_on_data,
        .on_status = ui_home_on_status,
    };
    err = ha_start(&ha_cb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "home assistant client failed: %s", esp_err_to_name(err));
    }
    log_ram("ha");

    err = health_start(ui_set_health);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "health monitor failed: %s", esp_err_to_name(err));
    }
}
