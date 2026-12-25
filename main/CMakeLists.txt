if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/secrets.h")
    message(FATAL_ERROR "Falta main/secrets.h: copiá main/secrets.example.h a main/secrets.h y completalo.")
endif()

idf_component_register(
    SRCS "main.c" "settings.c" "audio.c" "net.c" "backend.c" "health.c" "voice.c" "ui.c" "ui_home.c" "ui_cards.c" "ui_popup.c" "ui_entity.c" "ui_blocks.c" "ha.c" "lv_mem_psram.c"
         "fonts/font_es_16.c" "fonts/font_es_20.c" "fonts/font_es_28.c" "fonts/font_es_40.c"
         "fonts/font_mdi_24.c" "fonts/font_mdi_36.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_timer tcp_transport
             espressif__cjson esp-sr esp_codec_dev lvgl
             i2c io_extension rgb_lcd_port touch lvgl_port speaker_microphone
)

# lv_mem_psram.c provides LVGL's allocator; LVGL is linked after main, so pull the object in
# explicitly or the linker drops it before it sees LVGL's references.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u lv_malloc_core")
