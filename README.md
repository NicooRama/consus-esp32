# consus-esp32

Panel de voz para [consus-ai](../consus-ai) sobre una **Waveshare ESP32-S3-Touch-LCD-4.3C**
(ESP32-S3, 16 MB flash, 8 MB PSRAM, pantalla táctil 800×480, ES8311 + ES7210).

Decís **«Jarvis»**, hacés el pedido, el panel lo manda a consus-ai, muestra la respuesta en
pantalla y la lee en voz alta.

## Cómo funciona

1. **Wake word** «Jarvis» con ESP-SR (WakeNet9 `wn9_jarvis_tts`), o el botón **Hablar**.
2. **Grabación** hasta que dejás de hablar: VAD de WebRTC más un umbral sobre el ruido de fondo
   medido antes de la wake word, para que el ruido constante no deje el micrófono abierto.
3. **`POST /chat`** con el audio en WAV (16 kHz, mono) → texto de respuesta.
4. **Respuesta en pantalla** (markdown simplificado).
5. **`POST /chat/tts`** → WAV 16 kHz que se reproduce desde un buffer en PSRAM, así los
   cortes de WiFi no se escuchan.

Además, la pantalla **Casa** muestra las entidades del dashboard «Main Dashboard» de Home
Assistant (luces, enchufes, escenas, scripts, aspiradora, sensores) con estado en tiempo real.

Se puede cancelar en cualquier momento (también mientras «piensa»). El volumen y la red WiFi
se configuran desde la pantalla y quedan guardados en NVS.

## Estructura

| Ruta | Qué hay |
| --- | --- |
| `main/main.c` | Arranque: I2C, LCD, touch, LVGL, audio, WiFi, voz |
| `main/voice.c` | AFE + wake word + VAD, grabación, pedido al backend y reproducción |
| `main/audio.c` | Codecs ES8311 (parlante) y ES7210 (micrófonos) en un bus I2S full-duplex |
| `main/backend.c` | Cliente HTTP de `/chat` (multipart) y `/chat/tts` (WAV en streaming) |
| `main/net.c` | WiFi STA con reconexión y escaneo |
| `main/ui.c` | Pantallas LVGL: principal (estado, respuesta, volumen) y WiFi |
| `main/ha.c`, `main/ui_home.c` | Panel de Home Assistant: espeja un dashboard de Lovelace con estados en vivo |
| `main/settings.c` | NVS: WiFi, volumen, id de sesión |
| `main/fonts/` | Montserrat con Latin-1 + símbolos (generadas con `lv_font_conv`) |
| `components/` | Drivers de Waveshare (LCD RGB, GT911, CH422G, codecs) |
| `docs/PLAN.md` | Notas del proyecto, entorno y pruebas |

## Compilar y flashear

Requiere **ESP-IDF v5.5**.

```powershell
copy main\secrets.example.h main\secrets.h   # WiFi, consus-ai (URL + API key), Home Assistant (URL + token)
idf.py build
idf.py -p COM22 flash monitor                 # el primer flash también graba los modelos de voz
```

`main/secrets.h` está en `.gitignore`: nunca lo subas.

> En Windows con Git Bash/MSYS hay que borrar la variable `MSYSTEM` antes de usar `idf.py`.

## Notas de hardware

- El ESP32-S3 sólo tiene WiFi de **2.4 GHz**.
- Pines I2S: MCLK 6, SCLK 44, LRCK 16, DOUT 15, DIN 43. I2C: SDA 8, SCL 9.
- CH422G (0x24): EXIO1 reset del touch, EXIO2 backlight, EXIO3 amplificador del parlante.
- La RAM interna es escasa: los stacks de las tareas van a PSRAM
  (`xTaskCreatePinnedToCoreWithCaps`).
