idf_component_register(SRCS "provision_service.c" INCLUDE_DIRS "include"
    REQUIRES json esp_driver_uart esp_app_format settings_store wifi_service panel_mqtt ota_service)
