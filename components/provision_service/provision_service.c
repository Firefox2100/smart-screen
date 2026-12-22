#include "provision_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ota_service.h"
#include "panel_mqtt.h"
#include "sdkconfig.h"
#include "settings_store.h"
#include "wifi_service.h"

#define CONSOLE_UART CONFIG_ESP_CONSOLE_UART_NUM
#define LINE_SIZE 6144 /* fits a PEM certificate with its newlines escaped */

static char *line;

static const char *text_of(const cJSON *object, const char *key)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
    return value ? value : "";
}

/* Copy a request string into a fixed field; false if it does not fit. */
static bool copy_field(const cJSON *request, const char *key, char *out, size_t size)
{
    return strlcpy(out, text_of(request, key), size) < size;
}

static const char *command_wifi(const cJSON *request)
{
    wifi_profile_t profile = {.type = WIFI_PROFILE_PERSONAL};
    if (!copy_field(request, "ssid", profile.ssid, sizeof(profile.ssid)) || !profile.ssid[0] ||
        !copy_field(request, "password", profile.password, sizeof(profile.password))) {
        return "ssid or password missing or too long";
    }
    if (text_of(request, "username")[0]) {
        profile.type = WIFI_PROFILE_ENTERPRISE;
        profile.eap_method = !strcmp(text_of(request, "method"), "ttls") ? WIFI_EAP_TTLS_MSCHAPV2
                                                                       : WIFI_EAP_PEAP_MSCHAPV2;
        if (!copy_field(request, "username", profile.username, sizeof(profile.username)) ||
            !copy_field(request, "identity", profile.identity, sizeof(profile.identity)) ||
            !copy_field(request, "domain", profile.server_domain, sizeof(profile.server_domain)) ||
            !profile.identity[0] || !profile.server_domain[0]) {
            return "enterprise needs identity, username and server domain";
        }
    }
    const esp_err_t err = wifi_service_connect_and_save(&profile);
    return err == ESP_OK ? NULL : esp_err_to_name(err);
}

static const char *command_broker(const cJSON *request)
{
    panel_broker_config_t config = {0};
    if (!copy_field(request, "uri", config.uri, sizeof(config.uri)) ||
        !copy_field(request, "username", config.username, sizeof(config.username)) ||
        !copy_field(request, "password", config.password, sizeof(config.password))) {
        return "value too long";
    }
    return panel_mqtt_configure(&config) ? NULL : "invalid broker URI, or busy";
}

static const char *const ca_names[SETTINGS_CA_COUNT] = {"broker", "eap", "update"};

static const char *command_ca(const cJSON *request)
{
    for (unsigned i = 0; i < SETTINGS_CA_COUNT; ++i) {
        if (!strcmp(text_of(request, "name"), ca_names[i])) {
            const esp_err_t err = settings_store_set_ca((settings_ca_t)i, text_of(request, "pem"));
            return err == ESP_OK ? NULL : "not a PEM certificate, or too long";
        }
    }
    return "name must be broker, eap or update";
}

static const char *wifi_state_name(wifi_service_state_t state)
{
    switch (state) {
    case WIFI_SERVICE_CONNECTED: return "connected";
    case WIFI_SERVICE_CONNECTING: return "connecting";
    case WIFI_SERVICE_SCANNING: return "scanning";
    case WIFI_SERVICE_ERROR: return "error";
    case WIFI_SERVICE_DISCONNECTED: return "disconnected";
    default: return "off";
    }
}

static void add_status(cJSON *reply)
{
    cJSON_AddStringToObject(reply, "firmware", esp_app_get_description()->version);

    wifi_service_snapshot_t wifi;
    wifi_service_get_snapshot(&wifi);
    cJSON *item = cJSON_AddObjectToObject(reply, "wifi");
    cJSON_AddBoolToObject(item, "configured", settings_store_get_wifi()->type != WIFI_PROFILE_NONE);
    cJSON_AddStringToObject(item, "state", wifi_state_name(wifi.state));
    cJSON_AddStringToObject(item, "ip", wifi.ip_address);

    const panel_mqtt_state_t mqtt = panel_mqtt_state();
    char uri[192];
    panel_mqtt_get_broker_uri(uri, sizeof(uri));
    item = cJSON_AddObjectToObject(reply, "broker");
    cJSON_AddStringToObject(item, "uri", uri);
    cJSON_AddBoolToObject(item, "connected", mqtt.connected);
    cJSON_AddBoolToObject(item, "gateway_online", mqtt.gateway_online);

    item = cJSON_AddObjectToObject(reply, "certificates");
    for (unsigned i = 0; i < SETTINGS_CA_COUNT; ++i) {
        cJSON_AddBoolToObject(item, ca_names[i], settings_store_get_ca((settings_ca_t)i) != NULL);
    }

    ota_status_t ota;
    ota_service_get_status(&ota);
    item = cJSON_AddObjectToObject(reply, "update");
    cJSON_AddStringToObject(item, "url", settings_store_get_update_url());
    cJSON_AddStringToObject(item, "state", ota_service_state_name(ota.state));
    cJSON_AddStringToObject(item, "available", ota.available);
    cJSON_AddNumberToObject(item, "progress", ota.progress);
    cJSON_AddStringToObject(item, "error", ota.error);
    cJSON_AddBoolToObject(item, "awaiting_confirmation", ota.pending_verify);
    cJSON_AddStringToObject(item, "rolled_back", ota.rolled_back);

    item = cJSON_AddObjectToObject(reply, "memory");
    cJSON_AddNumberToObject(item, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(item, "internal_minimum", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void handle(const char *text)
{
    cJSON *request = cJSON_ParseWithOpts(text, NULL, true);
    const char *command = text_of(request, "cmd");
    const char *error = NULL;
    bool restart = false;
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddStringToObject(reply, "cmd", command);

    if (!strcmp(command, "status")) {
        add_status(reply);
    } else if (!strcmp(command, "wifi")) {
        error = command_wifi(request);
    } else if (!strcmp(command, "wifi-forget")) {
        error = wifi_service_forget() == ESP_OK ? NULL : "could not clear";
    } else if (!strcmp(command, "broker")) {
        error = command_broker(request);
    } else if (!strcmp(command, "ca")) {
        error = command_ca(request);
    } else if (!strcmp(command, "update-url")) {
        error = settings_store_set_update_url(text_of(request, "url")) == ESP_OK ? NULL
                                                                                : "must be an https:// address";
    } else if (!strcmp(command, "update-check")) {
        error = ota_service_check() ? NULL : "not configured, or busy";
    } else if (!strcmp(command, "update-install")) {
        error = ota_service_install() ? NULL : "no update available, or busy";
    } else if (!strcmp(command, "reboot")) {
        restart = true;
    } else {
        error = "unknown command";
    }

    cJSON_AddBoolToObject(reply, "ok", error == NULL);
    if (error) cJSON_AddStringToObject(reply, "error", error);
    char *out = cJSON_PrintUnformatted(reply);
    if (out) {
        printf("\nPANEL %s\n", out);
        fflush(stdout);
        cJSON_free(out);
    }
    cJSON_Delete(reply);
    cJSON_Delete(request);
    if (restart) {
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    }
}

static void serve(void *arg)
{
    size_t length = 0;
    bool overflow = false;
    for (;;) {
        char chunk[128];
        const int count = uart_read_bytes(CONSOLE_UART, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        for (int i = 0; i < count; ++i) {
            const char ch = chunk[i];
            if (ch == '\n' || ch == '\r') {
                line[length] = '\0';
                if (!overflow && !strncmp(line, "panel ", 6)) handle(line + 6);
                memset(line, 0, length); /* it may have held a password */
                length = 0;
                overflow = false;
            } else if (length < LINE_SIZE - 1) {
                line[length++] = ch;
            } else {
                overflow = true;
            }
        }
    }
}

esp_err_t provision_service_start(void)
{
    line = heap_caps_calloc(1, LINE_SIZE, MALLOC_CAP_SPIRAM);
    if (!line) return ESP_ERR_NO_MEM;
    const esp_err_t err = uart_driver_install(CONSOLE_UART, 1024, 0, 0, NULL, 0);
    if (err != ESP_OK) return err;
    return xTaskCreate(serve, "provision", 4608, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
