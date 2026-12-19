if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/secrets.h")
    message(FATAL_ERROR "Falta main/secrets.h: copiá main/secrets.example.h a main/secrets.h y completalo.")
endif()

idf_component_register(
    SRCS "main.c" "settings.c" "audio.c" "net.c" "backend.c" "voice.c" "ui.c"
         "fonts/font_es_20.c" "fonts/font_es_28.c" "fonts/font_es_40.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_timer
             espressif__cjson esp-sr esp_codec_dev lvgl
             i2c io_extension rgb_lcd_port touch lvgl_port speaker_microphone
)
