#pragma once

#include "backend.h"
#include "esp_err.h"

// Polls consus-ai's /health in the background (only while WiFi is up) and reports every
// result. The callback runs on the health task.
typedef void (*health_cb_t)(backend_health_t health, const char *detail);

esp_err_t health_start(health_cb_t cb);

// Checks right away instead of waiting for the next poll (e.g. after a failed request).
void health_check_now(void);
