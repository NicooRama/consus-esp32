#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings.h"

static const char *TAG = "net";

#define RETRY_MIN_MS 1000
#define RETRY_MAX_MS 30000

static net_state_cb_t s_cb;
static esp_timer_handle_t s_retry_timer;
static SemaphoreHandle_t s_scan_lock;
static volatile bool s_connected;
static volatile bool s_scanning;
static int s_retry_ms = RETRY_MIN_MS;
static char s_ssid[SETTINGS_SSID_MAX];

static void notify(net_state_t state, const char *detail)
{
    if (s_cb) {
        s_cb(state, s_ssid, detail);
    }
}

static void retry_cb(void *arg)
{
    if (!s_connected && !s_scanning) {
        notify(NET_CONNECTING, s_ssid);
        esp_wifi_connect();
    }
}

static const char *reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return "Red no encontrada";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "Contraseña incorrecta";
    case WIFI_REASON_ASSOC_LEAVE:
        return "Desconectado";
    default:
        return "Sin conexión";
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        notify(NET_CONNECTING, s_ssid);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = data;
        s_connected = false;
        ESP_LOGW(TAG, "disconnected (reason %d), retry in %d ms", ev->reason, s_retry_ms);
        notify(NET_DISCONNECTED, reason_text(ev->reason));
        if (!s_scanning) {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_ms * 1000);
            s_retry_ms = s_retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : s_retry_ms * 2;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_connected = true;
        s_retry_ms = RETRY_MIN_MS;
        ESP_LOGI(TAG, "connected to '%s' as %s", s_ssid, ip);
        notify(NET_CONNECTED, ip);
    }
}

static void apply_credentials(const char *ssid, const char *pass)
{
    wifi_config_t cfg = { 0 };
    strlcpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, pass, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
}

esp_err_t net_init(net_state_cb_t cb)
{
    s_cb = cb;
    s_scan_lock = xSemaphoreCreateMutex();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, "consus-panel");

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    const esp_timer_create_args_t timer_args = { .callback = retry_cb, .name = "wifi_retry" };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_retry_timer));

    char ssid[SETTINGS_SSID_MAX];
    char pass[SETTINGS_PASS_MAX];
    settings_get_wifi(ssid, pass);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    apply_credentials(ssid, pass);
    // Power save adds 100+ ms of latency to every HTTP round trip; the panel is mains powered.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    return esp_wifi_start();
}

esp_err_t net_connect(const char *ssid, const char *pass)
{
    esp_err_t err = settings_set_wifi(ssid, pass);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not save wifi: %s", esp_err_to_name(err));
    }
    esp_timer_stop(s_retry_timer);
    s_retry_ms = RETRY_MIN_MS;
    s_scanning = true;  // keep the disconnect handler from racing us with a retry
    esp_wifi_disconnect();
    apply_credentials(ssid, pass);
    s_scanning = false;
    notify(NET_CONNECTING, s_ssid);
    return esp_wifi_connect();
}

static int by_rssi_desc(const void *a, const void *b)
{
    return ((const wifi_ap_record_t *)b)->rssi - ((const wifi_ap_record_t *)a)->rssi;
}

int net_scan(wifi_ap_record_t *records, int max)
{
    xSemaphoreTake(s_scan_lock, portMAX_DELAY);
    s_scanning = true;
    esp_timer_stop(s_retry_timer);
    if (!s_connected) {
        // A pending connect attempt makes the driver refuse to scan.
        esp_wifi_disconnect();
    }

    int found = 0;
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        uint16_t n = 0;
        esp_wifi_scan_get_ap_num(&n);
        wifi_ap_record_t *all = calloc(n ? n : 1, sizeof(*all));
        if (all && esp_wifi_scan_get_ap_records(&n, all) == ESP_OK) {
            qsort(all, n, sizeof(*all), by_rssi_desc);
            for (int i = 0; i < n && found < max; i++) {
                if (!all[i].ssid[0]) {
                    continue;  // hidden network
                }
                bool dup = false;
                for (int j = 0; j < found && !dup; j++) {
                    dup = strcmp((char *)records[j].ssid, (char *)all[i].ssid) == 0;
                }
                if (!dup) {
                    records[found++] = all[i];
                }
            }
        } else {
            esp_wifi_clear_ap_list();
        }
        free(all);
    }

    s_scanning = false;
    if (!s_connected) {
        notify(NET_CONNECTING, s_ssid);
        esp_wifi_connect();
    }
    xSemaphoreGive(s_scan_lock);
    ESP_LOGI(TAG, "scan found %d networks", found);
    return found;
}

bool net_is_connected(void)
{
    return s_connected;
}
