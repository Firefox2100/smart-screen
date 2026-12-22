idf_component_register(SRCS "ota_service.c" "ota_version.c" INCLUDE_DIRS "include"
    REQUIRES app_update esp_https_ota esp_http_client esp_app_format json mbedtls esp_timer
             settings_store wifi_service)
