#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi_types.h"

typedef enum {
    NET_DISCONNECTED = 0,
    NET_CONNECTING,
    NET_CONNECTED,
} net_state_t;

// Called from the WiFi event task on every state change. `detail` is the IP when
// connected, the SSID while connecting, and a reason when disconnected.
typedef void (*net_state_cb_t)(net_state_t state, const char *ssid, const char *detail);

esp_err_t net_init(net_state_cb_t cb);

// Saves the credentials and reconnects with them.
esp_err_t net_connect(const char *ssid, const char *pass);

// Blocking scan (~2-3 s). Returns how many records were written, deduplicated by SSID
// and sorted by signal strength.
int net_scan(wifi_ap_record_t *records, int max);

bool net_is_connected(void);
