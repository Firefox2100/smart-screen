#include "wifi_service.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_eap_client.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define MAX_RETRIES 5

static const char *TAG = "wifi_service";
static SemaphoreHandle_t state_mutex;
static wifi_service_snapshot_t state;
static esp_netif_t *station_netif;
static uint8_t retry_count;
static bool has_profile;
static bool connection_active;

/* An enterprise password is only sent to a server that proves it belongs to the expected domain,
 * signed by the provisioned authority if there is one, else by a public one. */
static esp_err_t require_server_identity(const char *domain)
{
    if (domain[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    const char *ca = settings_store_get_ca(SETTINGS_CA_EAP);
    if (ca) {
        ESP_RETURN_ON_ERROR(esp_eap_client_set_ca_cert((const unsigned char *)ca, strlen(ca) + 1), TAG,
                            "set EAP CA");
    } else {
        esp_eap_client_clear_ca_cert();
        ESP_RETURN_ON_ERROR(esp_eap_client_use_default_cert_bundle(true), TAG, "use certificate bundle");
    }
    return esp_eap_client_set_domain_name(domain);
}

static void set_state(wifi_service_state_t new_state, esp_err_t error)
{
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    state.state = new_state;
    state.last_error = error;
    xSemaphoreGive(state_mutex);
}

static bool is_enterprise_auth(wifi_auth_mode_t mode)
{
    return mode == WIFI_AUTH_WPA2_ENTERPRISE || mode == WIFI_AUTH_WPA3_ENTERPRISE ||
           mode == WIFI_AUTH_WPA2_WPA3_ENTERPRISE;
}

static esp_err_t apply_profile(const wifi_profile_t *profile)
{
    wifi_config_t config = {0};
    strlcpy((char *)config.sta.ssid, profile->ssid, sizeof(config.sta.ssid));
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    esp_wifi_sta_enterprise_disable();
    if (profile->type == WIFI_PROFILE_PERSONAL) {
        strlcpy((char *)config.sta.password, profile->password, sizeof(config.sta.password));
        config.sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
    } else if (profile->type == WIFI_PROFILE_ENTERPRISE) {
        if (profile->identity[0] == '\0' || profile->username[0] == '\0' || profile->password[0] == '\0') {
            return ESP_ERR_INVALID_ARG;
        }
        ESP_RETURN_ON_ERROR(require_server_identity(profile->server_domain), TAG, "require server identity");
        ESP_RETURN_ON_ERROR(
            esp_eap_client_set_identity((const uint8_t *)profile->identity, strlen(profile->identity)),
            TAG,
            "set EAP identity");
        ESP_RETURN_ON_ERROR(
            esp_eap_client_set_username((const uint8_t *)profile->username, strlen(profile->username)),
            TAG,
            "set EAP username");
        ESP_RETURN_ON_ERROR(
            esp_eap_client_set_password((const uint8_t *)profile->password, strlen(profile->password)),
            TAG,
            "set EAP password");
        if (profile->eap_method == WIFI_EAP_TTLS_MSCHAPV2) {
            ESP_RETURN_ON_ERROR(
                esp_eap_client_set_ttls_phase2_method(ESP_EAP_TTLS_PHASE2_MSCHAPV2),
                TAG,
                "set TTLS phase 2");
            ESP_RETURN_ON_ERROR(esp_eap_client_set_eap_methods(ESP_EAP_TYPE_TTLS), TAG, "set EAP-TTLS");
        } else {
            ESP_RETURN_ON_ERROR(esp_eap_client_set_eap_methods(ESP_EAP_TYPE_PEAP), TAG, "set EAP-PEAP");
        }
        ESP_RETURN_ON_ERROR(esp_wifi_sta_enterprise_enable(), TAG, "enable enterprise Wi-Fi");
    } else {
        return ESP_ERR_INVALID_ARG;
    }

    return esp_wifi_set_config(WIFI_IF_STA, &config);
}

static void handle_scan_done(void)
{
    uint16_t count = WIFI_SERVICE_MAX_NETWORKS;
    wifi_ap_record_t records[WIFI_SERVICE_MAX_NETWORKS] = {0};
    esp_err_t err = esp_wifi_scan_get_ap_records(&count, records);
    if (err != ESP_OK) {
        set_state(WIFI_SERVICE_ERROR, err);
        return;
    }

    xSemaphoreTake(state_mutex, portMAX_DELAY);
    state.network_count = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (records[i].ssid[0] == '\0') {
            continue;
        }
        bool duplicate = false;
        for (size_t j = 0; j < state.network_count; ++j) {
            if (strcmp(state.networks[j].ssid, (const char *)records[i].ssid) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate || state.network_count == WIFI_SERVICE_MAX_NETWORKS) {
            continue;
        }
        wifi_network_t *network = &state.networks[state.network_count++];
        strlcpy(network->ssid, (const char *)records[i].ssid, sizeof(network->ssid));
        network->rssi = records[i].rssi;
        network->enterprise = is_enterprise_auth(records[i].authmode);
        network->secured = records[i].authmode != WIFI_AUTH_OPEN;
    }
    state.state = connection_active
                      ? WIFI_SERVICE_CONNECTED
                      : (has_profile ? WIFI_SERVICE_DISCONNECTED : WIFI_SERVICE_DISABLED);
    state.last_error = ESP_OK;
    xSemaphoreGive(state_mutex);
}

static void event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        handle_scan_done();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (has_profile) {
            set_state(WIFI_SERVICE_CONNECTING, ESP_OK);
            esp_wifi_connect();
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disconnected = event_data;
        connection_active = false;
        if (has_profile && retry_count++ < MAX_RETRIES) {
            set_state(WIFI_SERVICE_CONNECTING, ESP_OK);
            esp_wifi_connect();
        } else {
            set_state(WIFI_SERVICE_ERROR, disconnected ? disconnected->reason : ESP_FAIL);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *got_ip = event_data;
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        state.state = WIFI_SERVICE_CONNECTED;
        state.last_error = ESP_OK;
        strlcpy(state.connected_ssid, settings_store_get_wifi()->ssid, sizeof(state.connected_ssid));
        snprintf(state.ip_address, sizeof(state.ip_address), IPSTR, IP2STR(&got_ip->ip_info.ip));
        xSemaphoreGive(state_mutex);
        connection_active = true;
        retry_count = 0;
        ESP_LOGI(TAG, "Connected to Wi-Fi; IP acquired");
    }
}

esp_err_t wifi_service_init(void)
{
    state_mutex = xSemaphoreCreateMutex();
    if (state_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    state.state = WIFI_SERVICE_DISABLED;

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "initialize network interface");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "create event loop");
    station_netif = esp_netif_create_default_wifi_sta();
    if (station_netif == NULL) {
        return ESP_ERR_NO_MEM;
    }
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_config), TAG, "initialize Wi-Fi");
    ESP_RETURN_ON_ERROR(
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL),
        TAG,
        "register Wi-Fi events");
    ESP_RETURN_ON_ERROR(
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL),
        TAG,
        "register IP events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "select RAM Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set station mode");

    const wifi_profile_t *profile = settings_store_get_wifi();
    has_profile = profile->type != WIFI_PROFILE_NONE;
    if (has_profile) {
        /* A saved profile that can no longer be used (an enterprise one from before server
         * validation) must not stop the panel booting; the user re-enters it on the Wi-Fi page. */
        const esp_err_t applied = apply_profile(profile);
        if (applied != ESP_OK) {
            ESP_LOGW(TAG, "Saved Wi-Fi profile not used: %s", esp_err_to_name(applied));
            has_profile = false;
            set_state(WIFI_SERVICE_ERROR, applied);
        }
    }
    return esp_wifi_start();
}

esp_err_t wifi_service_scan(void)
{
    set_state(WIFI_SERVICE_SCANNING, ESP_OK);
    wifi_scan_config_t config = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&config, false);
    if (err != ESP_OK) {
        set_state(WIFI_SERVICE_ERROR, err);
    }
    return err;
}

esp_err_t wifi_service_connect_and_save(const wifi_profile_t *profile)
{
    ESP_RETURN_ON_FALSE(profile != NULL, ESP_ERR_INVALID_ARG, TAG, "missing profile");
    esp_wifi_disconnect();
    ESP_RETURN_ON_ERROR(apply_profile(profile), TAG, "apply Wi-Fi profile");
    ESP_RETURN_ON_ERROR(settings_store_set_wifi(profile), TAG, "save Wi-Fi profile");
    has_profile = true;
    connection_active = false;
    retry_count = 0;
    set_state(WIFI_SERVICE_CONNECTING, ESP_OK);
    return esp_wifi_connect();
}

esp_err_t wifi_service_forget(void)
{
    has_profile = false;
    connection_active = false;
    retry_count = 0;
    esp_wifi_disconnect();
    esp_wifi_sta_enterprise_disable();
    ESP_RETURN_ON_ERROR(settings_store_clear_wifi(), TAG, "clear Wi-Fi profile");
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    state.state = WIFI_SERVICE_DISABLED;
    state.connected_ssid[0] = '\0';
    state.ip_address[0] = '\0';
    state.last_error = ESP_OK;
    xSemaphoreGive(state_mutex);
    return ESP_OK;
}

void wifi_service_get_snapshot(wifi_service_snapshot_t *snapshot)
{
    if (snapshot == NULL || state_mutex == NULL) {
        return;
    }
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    *snapshot = state;
    xSemaphoreGive(state_mutex);

    wifi_ap_record_t ap;
    snapshot->rssi_valid = snapshot->state == WIFI_SERVICE_CONNECTED &&
                           esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    snapshot->rssi = snapshot->rssi_valid ? ap.rssi : 0;
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(snapshot->mac, sizeof(snapshot->mac), "%02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snapshot->mac[0] = '\0';
    }
}

