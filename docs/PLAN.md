# Asistente de voz en Waveshare ESP32-S3-Touch-LCD-4.3C

Contexto traspasado desde una sesión anterior (2026-12-19). Leer esto antes de continuar.

## Objetivo
Usar la placa como:
1. **Asistente de voz propio** (NO ligado a Home Assistant): se despierta con una wake word y hace pedidos a mis aplicaciones (p. ej. la app de reloj / alarmas).
2. **Opcional:** panel táctil de Home Assistant en la misma pantalla.

## Hardware (comprado en MercadoLibre: "Esp32-s3 4.3 Touch Con Carcasa Doble Mic Parlante Wifi Ble5")
- Waveshare **ESP32-S3-Touch-LCD-4.3C** ("4.3inch AI Voice Touch Display", con carcasa)
- MCU: ESP32-S3-WROOM-1-**N16R8** → 16 MB flash, 8 MB PSRAM (octal), 240 MHz dual core, WiFi 2.4 GHz + BLE 5
- Pantalla 4.3" táctil capacitiva (Waveshare dice 800×480; una tabla suya dice 800×400 — verificar)
- **Audio integrado:**
  - Doble micrófono → **ES7210** (ADC 4 canales, con referencia para cancelación de eco/AEC)
  - **ES8311** codec → salida a parlante por conector **MX1.25 2 pines**
  - El parlante puede no venir incluido (verificar en la caja). Si falta: parlante chico 8 Ω 1–3 W con MX1.25.
- Alimentación: 5–36 V de entrada, lógica 3.3 V. Pocos GPIO libres (los usa la pantalla RGB) — irrelevante para audio porque ya está integrado.
- **No incluye cable USB**: usar USB-C *de datos*.

Docs: https://docs.waveshare.com/ESP32-S3-Touch-LCD-4.3C

## Entorno
- **Home Assistant:** `http://192.168.1.38:8124/` (LAN; puerto 8124, no el default 8123). Para el panel opcional / tools de HA hace falta un long-lived token.
- La placa enumera en Windows como USB nativo `VID_303A&PID_1001` → **COM22** (2026-12-19). Hay que usar un puerto USB específico de la PC; en otros no enciende.
- Chip verificado con esptool: ESP32-S3 rev v0.2, flash 16 MB, PSRAM 8 MB, MAC 14:c1:9f:54:be:10.
- Backup del firmware de fábrica: `backup/factory-4.3C-16MB.bin` (restaurar con `esptool write-flash 0 <bin>`).

## Toolchain (instalado 2026-12-19)
- ESP-IDF **v5.5.2** (misma versión que el firmware de fábrica) vía EIM CLI en `F:\esp\v5.5.2\esp-idf`; tools/python en `C:\Espressif\tools`.
- Activar en PowerShell: `. C:\Espressif\tools\Microsoft.v5.5.2.PowerShell_profile.ps1`
- **Gotcha:** si la shell hereda variables de Git Bash, `idf.py` aborta con "MSys/Mingw is no longer supported" → antes de activar: `Remove-Item Env:MSYSTEM`.
- Ejemplos de Waveshare clonados en `vendor/waveshare-4.3C/examples/esp-idf` (01–14; el 11 = grabar/reproducir, el 13 = LVGL + audio).
- El firmware de fábrica (esp-brookesia + XiaoZhi) ya trae ESP-SR/WakeNet. El music player de la demo crashea sin microSD (bug de la demo, no hardware).
- Ejemplo 11 flasheado y funcionando (graba y reproduce 5 s, sin errores en el log).

## Backend: consus-ai (ya existe)
- Python FastAPI + agente LangGraph (OpenAI) con tools vía MCP. Código en `consus-ai/`, corre en `192.168.1.38:8010`.
- Base: `http://192.168.1.38:8010/consus-ai/api` (ojo: `/consus-ai`, no `/consus-aii`). Health: `/health`.
- Auth: header `X-API-Key` (la key NO va en este archivo ni en git).
- `POST /chat` (o `/chat/stream` SSE) multipart: `audio` = WAV 16 kHz mono 16-bit **con header RIFF**, `session_id` = `esp32-<mac>`. STT = OpenAI whisper-1 en español. 422 = "no se detectó voz".
- Probado 2026-12-19 desde la PC con WAV 16 kHz → 200 en ~7.5 s.
- **Falta:** la API no devuelve audio (no hay TTS por HTTP). Hay TTS en `src/voice/tts/` (OpenAI / Kokoro / pyttsx3) sólo para el modo voz local.

## Decisiones tomadas
- **Home Assistant NO corre en la placa** (necesita Linux: RPi / mini PC / HA Green). La placa sólo puede ser cliente/panel de HA.
- **La voz no pasa por Home Assistant.** Va directo a un backend propio.
- **Firmware propio en ESP-IDF** (no ESPHome): hay reportes de que con ESPHome el mic/parlante de esta placa no funcionan, y la demo de fábrica sí.

## Arquitectura
```
[ESP32-S3 4.3C]                              [Backend propio]
 mics (ES7210) → ESP-SR: AEC + VAD + WakeNet
   └─ wake word detectada → graba hasta silencio
      → envía audio por WebSocket ───────→  STT (Whisper local o API)
                                            → Claude con tools = APIs de mis apps
                                              (p. ej. crear/listar alarmas en la app de reloj;
                                               posible vía MCP como los que ya tengo)
                                            → TTS
 parlante (ES8311) ← audio respuesta ←────── 
 pantalla (LVGL): estados "escuchando / pensando / respuesta" + texto
 (opcional) panel HA en LVGL vía API REST/WebSocket de HA con long-lived token
```

### Firmware (ESP-IDF)
- `esp_codec_dev` para ES7210 / ES8311
- **ESP-SR**: AFE (AEC + VAD) + **WakeNet** (palabras predefinidas; palabra propia requiere entrenamiento — alternativa: microWakeWord con TFLite Micro)
- **LVGL** para la UI; driver RGB de `esp_lcd` (requiere PSRAM habilitada en OPI)
- Si se usa Arduino IDE: board "ESP32S3 Dev Module", Flash 16MB, PSRAM "OPI PSRAM"

### Backend
- Servicio Node/TypeScript (mismo stack que el resto de consus)
- Endpoint WebSocket para recibir audio y devolver audio + texto
- Claude con tools que llaman a las APIs de mis apps

## Próximos pasos
1. Cargar la **demo de fábrica de Waveshare** (wiki) y confirmar que mics y parlante funcionan.
2. Ubicar la **app de reloj** (no estaba en Downloads) y documentar su API → primera tool.
3. Decidir por dónde empezar: backend de voz o firmware.

## Panel de Home Assistant (pantalla «Casa»)

- Botón con ícono de casa en el encabezado → pantalla «Casa». Decir «Jarvis» ahí vuelve a la pantalla de Consus.
- `main/ha.c`: cliente WebSocket propio (sobre `esp_transport_ws`, stack en PSRAM) contra `SECRET_HA_URL`
  con `SECRET_HA_TOKEN` (long-lived token, sólo en `secrets.h`).
  1. `lovelace/config` del dashboard `HA_DASHBOARD` (`main-dashboard`) → lista de encabezados y entidades.
     Entiende vistas «sections» (tile, button, heading) y masonry (entities, tile). Se omiten image/camera/media_player.
  2. `subscribe_entities` con esas entidades → estados en vivo.
  3. `call_service` para las acciones. Reconecta solo cada 5 s.
- **Qué se muestra se edita en HA**, en el dashboard: no hace falta reflashear (se relee al reconectar o reiniciar).
- `main/ui_home.c`: tiles 182×104. Luz: toque = toggle, mantener = brillo. Switch/fan: toggle.
  Escena/script/button: ejecutar. Aspiradora: popup con Limpiar / Pausar / A la base. Sensores: sólo lectura.
- Íconos: `mdi:*` de la card o del atributo `icon`, si no por dominio/device_class. Sólo están los de
  `main/mdi_icons.h` (fuentes `font_mdi_24/36`). Para agregar íconos: sumar el nombre a la lista, regenerar
  `mdi_icons.h` desde `@mdi/font` (`materialdesignicons.css`) y las fuentes con
  `npx lv_font_conv --font materialdesignicons-webfont.ttf -r <codepoints> --size 24|36 --bpp 4 --format lvgl`.
- LVGL usa un allocator propio en PSRAM (`main/lv_mem_psram.c`, `CONFIG_LV_USE_CUSTOM_MALLOC`) para no
  gastar RAM interna en widgets.
- Futuro: frontend web para elegir entidades (hoy la configuración es el dashboard de HA).

## UI blocks (tarjetas de las respuestas)

- El firmware usa `POST /chat/stream` (SSE) en vez de `/chat`: el texto aparece mientras llega, las
  `phase` («Revisando tu stock…») se muestran bajo el círculo, y los `ui_blocks` se dibujan debajo
  de la respuesta. El TTS sigue siendo del texto completo, al terminar el stream.
- Componentes (los mismos que la app Android): `card` {title, description, icon, items} y
  `card-row` {title, description, icon}; anidables. Desconocidos se ignoran. `main/ui_blocks.c`.
- Íconos: URLs de imágenes (https, jpg/png/webp, grandes). La placa no las baja directo: pide
  `GET /chat/thumb?url=…&size=56|28` a consus-ai, que devuelve píxeles RGB565A8 crudos
  (`size*size*2` color + `size*size` alfa) listos para LVGL. Se cargan en segundo plano.
