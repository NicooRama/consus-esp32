// Copiá este archivo como secrets.h (que está en .gitignore) y completá los valores.
// El WiFi de acá es sólo el valor inicial: desde la pantalla de WiFi se puede cambiar,
// y lo elegido ahí queda guardado en NVS y tiene prioridad.
#pragma once

#define SECRET_WIFI_SSID    "mi-red"
#define SECRET_WIFI_PASS    "mi-password"

// Base de la API de consus-ai, sin barra final.
#define SECRET_BACKEND_URL  "http://192.168.1.38:8010/consus-ai/api"
#define SECRET_API_KEY      "api-key-de-consus-ai"

// Home Assistant (panel táctil). Token: perfil de HA → Seguridad → Tokens de acceso de larga duración.
#define SECRET_HA_URL       "http://192.168.1.38:8124"
#define SECRET_HA_TOKEN     "long-lived-access-token"
