idf_component_register(
    SRCS "wifi_service.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_event esp_netif settings_store wpa_supplicant mbedtls
)
