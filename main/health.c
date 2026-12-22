#include "health.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "net.h"

static const char *TAG = "health";

#define POLL_OK_MS    60000  // healthy: check once a minute
#define POLL_BAD_MS   15000  // degraded or down: check often so recovery shows quickly
#define NO_WIFI_MS     2000

static health_cb_t s_cb;
static TaskHandle_t s_task;

static void health_task(void *arg)
{
    backend_health_t last = BACKEND_HEALTH_UNKNOWN;
    char detail[160];
    for (;;) {
        if (!net_is_connected()) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(NO_WIFI_MS));
            continue;
        }
        backend_health_t h = backend_health(detail, sizeof(detail));
        if (h != last) {
            ESP_LOGI(TAG, "consus-ai: %d -> %d %s", last, h, detail);
            last = h;
        }
        if (s_cb) {
            s_cb(h, detail);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(h == BACKEND_HEALTH_OK ? POLL_OK_MS : POLL_BAD_MS));
    }
}

esp_err_t health_start(health_cb_t cb)
{
    s_cb = cb;
    if (xTaskCreatePinnedToCoreWithCaps(health_task, "health", 4096, NULL, 2, &s_task, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void health_check_now(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}
