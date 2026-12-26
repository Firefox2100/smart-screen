idf_component_register(SRCS "panel_mqtt.c" "mqtt_common.c" "mqtt_router.c" "mqtt_home.c" "mqtt_camera.c"
         "mqtt_devices.c" "mqtt_energy.c" "mqtt_weather.c" "mqtt_todo.c" "mqtt_alerts.c"
    INCLUDE_DIRS "include"
    REQUIRES mqtt json esp-tls lwip nvs_flash esp_timer storage_service settings_store)
