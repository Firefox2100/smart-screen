#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "settings_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_SERVICE_MAX_NETWORKS 16

typedef enum {
    WIFI_SERVICE_DISABLED = 0,
    WIFI_SERVICE_DISCONNECTED,
    WIFI_SERVICE_SCANNING,
    WIFI_SERVICE_CONNECTING,
    WIFI_SERVICE_CONNECTED,
    WIFI_SERVICE_ERROR,
} wifi_service_state_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool enterprise;
    bool secured;
} wifi_network_t;

typedef struct {
    wifi_service_state_t state;
    wifi_network_t networks[WIFI_SERVICE_MAX_NETWORKS];
    size_t network_count;
    char connected_ssid[33];
    char ip_address[16];
    bool rssi_valid; /* true while connected and the access point reports a signal */
    int8_t rssi;     /* dBm of the connected access point */
    char mac[18];    /* this device's station MAC, "aa:bb:cc:dd:ee:ff" */
    esp_err_t last_error;
} wifi_service_snapshot_t;

esp_err_t wifi_service_init(void);
esp_err_t wifi_service_scan(void);
esp_err_t wifi_service_connect_and_save(const wifi_profile_t *profile);
esp_err_t wifi_service_forget(void);
void wifi_service_get_snapshot(wifi_service_snapshot_t *snapshot);

#ifdef __cplusplus
}
#endif

