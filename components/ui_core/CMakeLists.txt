idf_component_register(
    SRCS "ui_core.c" "ui_theme.c" "ui_nav.c" "ui_status.c" "ui_template.c" "page_home.c" "page_devices.c" "page_settings.c" "page_wifi.c" "page_cameras.c" "page_energy.c" "page_todo.c" "ui_device_info.c" "ui_alerts.c" "ui_weather.c" "ui_idle.c" "ui_light.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl board_waveshare_7b settings_store storage_service wifi_service panel_mqtt ota_service esp_app_format esp_system esp_timer heap
)

