#include "settings_store.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"

#define SETTINGS_NAMESPACE "settings"
#define SETTINGS_SCHEMA_VERSION 2
#define DEFAULT_BRIGHTNESS 70

static const char *TAG = "settings";
static app_settings_t settings = {.brightness = DEFAULT_BRIGHTNESS};
static wifi_profile_t wifi_profile;
static nvs_handle_t settings_handle;
static bool initialized;
static const char *const ca_keys[SETTINGS_CA_COUNT] = {"ca_broker", "ca_eap", "ca_update"};
/* Allocated once and never freed: the Wi-Fi supplicant keeps a pointer to the text. */
static char *ca_text[SETTINGS_CA_COUNT];
static char update_url[SETTINGS_URL_SIZE];

static esp_err_t load_certificates_and_url(void)
{
    for (unsigned i = 0; i < SETTINGS_CA_COUNT; ++i) {
        ca_text[i] = heap_caps_calloc(1, SETTINGS_CA_SIZE, MALLOC_CAP_SPIRAM);
        if (!ca_text[i]) return ESP_ERR_NO_MEM;
        size_t size = SETTINGS_CA_SIZE;
        if (nvs_get_str(settings_handle, ca_keys[i], ca_text[i], &size) != ESP_OK) ca_text[i][0] = '\0';
    }
    size_t size = sizeof(update_url);
    if (nvs_get_str(settings_handle, "update_url", update_url, &size) != ESP_OK) update_url[0] = '\0';
    return ESP_OK;
}

static esp_err_t store_string(const char *key, const char *value)
{
    if (value[0]) {
        ESP_RETURN_ON_ERROR(nvs_set_str(settings_handle, key, value), TAG, "write setting");
    } else {
        const esp_err_t err = nvs_erase_key(settings_handle, key);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    }
    return nvs_commit(settings_handle);
}

const char *settings_store_get_ca(settings_ca_t which)
{
    return (unsigned)which < SETTINGS_CA_COUNT && ca_text[which] && ca_text[which][0] ? ca_text[which] : NULL;
}

esp_err_t settings_store_set_ca(settings_ca_t which, const char *pem)
{
    if (!initialized || (unsigned)which >= SETTINGS_CA_COUNT) return ESP_ERR_INVALID_STATE;
    if (!pem) pem = "";
    if (strlen(pem) >= SETTINGS_CA_SIZE || (pem[0] && !strstr(pem, "-----BEGIN CERTIFICATE-----"))) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(store_string(ca_keys[which], pem), TAG, "store certificate");
    strlcpy(ca_text[which], pem, SETTINGS_CA_SIZE);
    return ESP_OK;
}

const char *settings_store_get_update_url(void)
{
    return update_url;
}

esp_err_t settings_store_set_update_url(const char *url)
{
    if (!initialized) return ESP_ERR_INVALID_STATE;
    if (!url) url = "";
    if (strlen(url) >= sizeof(update_url) || (url[0] && strncmp(url, "https://", 8))) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(store_string("update_url", url), TAG, "store update address");
    strlcpy(update_url, url, sizeof(update_url));
    return ESP_OK;
}

esp_err_t settings_store_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &settings_handle), TAG, "open NVS");

    uint8_t version = 0;
    esp_err_t err = nvs_get_u8(settings_handle, "schema", &version);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_erase_all(settings_handle), TAG, "reset incompatible settings");
        ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "schema", SETTINGS_SCHEMA_VERSION), TAG, "write schema");
        ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "brightness", DEFAULT_BRIGHTNESS), TAG, "write default brightness");
        ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit defaults");
    } else if (err == ESP_OK && version == 1) {
        ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "schema", SETTINGS_SCHEMA_VERSION), TAG, "migrate schema");
        ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit migration");
    } else if (err == ESP_OK && version != SETTINGS_SCHEMA_VERSION) {
        ESP_RETURN_ON_ERROR(nvs_erase_all(settings_handle), TAG, "reset incompatible settings");
        ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "schema", SETTINGS_SCHEMA_VERSION), TAG, "write schema");
        ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "brightness", DEFAULT_BRIGHTNESS), TAG, "write default brightness");
        ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit defaults");
    } else {
        ESP_RETURN_ON_ERROR(err, TAG, "read schema");
    }

    err = nvs_get_u8(settings_handle, "brightness", &settings.brightness);
    if (err == ESP_ERR_NVS_NOT_FOUND || settings.brightness > 100) {
        settings.brightness = DEFAULT_BRIGHTNESS;
    } else {
        ESP_RETURN_ON_ERROR(err, TAG, "read brightness");
    }

    initialized = true;
    ESP_RETURN_ON_ERROR(load_certificates_and_url(), TAG, "load certificates");
    size_t profile_size = sizeof(wifi_profile);
    memset(&wifi_profile, 0, sizeof(wifi_profile)); /* an older, shorter blob leaves the tail empty */
    err = nvs_get_blob(settings_handle, "wifi", &wifi_profile, &profile_size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        memset(&wifi_profile, 0, sizeof(wifi_profile));
    } else if (err != ESP_OK ||
               (profile_size != sizeof(wifi_profile) &&
                profile_size != offsetof(wifi_profile_t, server_domain)) || /* before server_domain */
               wifi_profile.type > WIFI_PROFILE_ENTERPRISE) {
        ESP_LOGW(TAG, "Ignoring invalid Wi-Fi profile");
        memset(&wifi_profile, 0, sizeof(wifi_profile));
    }
    ESP_LOGI(TAG, "Loaded settings: brightness=%u", settings.brightness);
    return ESP_OK;
}

const wifi_profile_t *settings_store_get_wifi(void)
{
    return &wifi_profile;
}

esp_err_t settings_store_set_wifi(const wifi_profile_t *profile)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (profile == NULL || profile->type == WIFI_PROFILE_NONE || profile->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_profile_t copy = *profile;
    copy.ssid[sizeof(copy.ssid) - 1] = '\0';
    copy.password[sizeof(copy.password) - 1] = '\0';
    copy.identity[sizeof(copy.identity) - 1] = '\0';
    copy.username[sizeof(copy.username) - 1] = '\0';
    copy.server_domain[sizeof(copy.server_domain) - 1] = '\0';
    ESP_RETURN_ON_ERROR(nvs_set_blob(settings_handle, "wifi", &copy, sizeof(copy)), TAG, "write Wi-Fi profile");
    ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit Wi-Fi profile");
    wifi_profile = copy;
    return ESP_OK;
}

esp_err_t settings_store_clear_wifi(void)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_erase_key(settings_handle, "wifi");
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        return err;
    }
    ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit Wi-Fi clear");
    memset(&wifi_profile, 0, sizeof(wifi_profile));
    return ESP_OK;
}

const app_settings_t *settings_store_get(void)
{
    return &settings;
}

esp_err_t settings_store_set_brightness(uint8_t brightness)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (brightness > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    if (brightness == settings.brightness) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(nvs_set_u8(settings_handle, "brightness", brightness), TAG, "write brightness");
    ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit brightness");
    settings.brightness = brightness;
    return ESP_OK;
}

esp_err_t settings_store_factory_reset(void)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(nvs_erase_all(settings_handle), TAG, "erase settings");
    ESP_RETURN_ON_ERROR(nvs_commit(settings_handle), TAG, "commit reset");
    settings.brightness = DEFAULT_BRIGHTNESS;
    memset(&wifi_profile, 0, sizeof(wifi_profile));
    for (unsigned i = 0; i < SETTINGS_CA_COUNT; ++i) ca_text[i][0] = '\0';
    update_url[0] = '\0';
    return ESP_OK;
}

