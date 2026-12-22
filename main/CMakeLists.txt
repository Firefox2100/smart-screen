idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES board_waveshare_7b settings_store storage_service wifi_service ui_core esp_lvgl_adapter panel_mqtt ota_service provision_service
)

