#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t brightness;
} app_settings_t;

typedef enum {
    WIFI_PROFILE_NONE = 0,
    WIFI_PROFILE_PERSONAL,
    WIFI_PROFILE_ENTERPRISE,
} wifi_profile_type_t;

typedef enum {
    WIFI_EAP_TTLS_MSCHAPV2 = 0,
    WIFI_EAP_PEAP_MSCHAPV2,
} wifi_eap_method_t;

typedef struct {
    wifi_profile_type_t type;
    wifi_eap_method_t eap_method;
    char ssid[33];
    char password[65];
    char identity[65];
    char username[65];
    /* Enterprise only: the RADIUS server's certificate must be for this domain. Keep new fields
     * after this point so profiles saved by older firmware still load. */
    char server_domain[65];
} wifi_profile_t;

/* Certificate authorities provisioned over USB, as PEM text. Kept in NVS rather than built into the
 * firmware, so one release image works for any installation and settings survive updates. */
typedef enum {
    SETTINGS_CA_BROKER, /* private authority of a TLS broker */
    SETTINGS_CA_EAP,    /* private authority of an enterprise Wi-Fi network */
    SETTINGS_CA_UPDATE, /* private authority of a self-hosted update server */
    SETTINGS_CA_COUNT,
} settings_ca_t;

#define SETTINGS_CA_SIZE 4096
#define SETTINGS_URL_SIZE 192

esp_err_t settings_store_init(void);
/** The PEM, or NULL when none is stored (the public certificate bundle then applies). */
const char *settings_store_get_ca(settings_ca_t which);
/** Store a PEM; NULL or "" removes it. */
esp_err_t settings_store_set_ca(settings_ca_t which, const char *pem);
/** Address of the update manifest, or "" when updates are not configured. */
const char *settings_store_get_update_url(void);
esp_err_t settings_store_set_update_url(const char *url);
const app_settings_t *settings_store_get(void);
esp_err_t settings_store_set_brightness(uint8_t brightness);
const wifi_profile_t *settings_store_get_wifi(void);
esp_err_t settings_store_set_wifi(const wifi_profile_t *profile);
esp_err_t settings_store_clear_wifi(void);
esp_err_t settings_store_factory_reset(void);

#ifdef __cplusplus
}
#endif

