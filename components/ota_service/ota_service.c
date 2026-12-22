#include "ota_service.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ota_version.h"
#include "settings_store.h"
#include "wifi_service.h"

#define MANIFEST_LIMIT 1024
#define FIRST_CHECK_US (60LL * 1000000)
#define CHECK_PERIOD_US (6LL * 3600 * 1000000)
#define PROBATION_US (5LL * 60 * 1000000)

static const char *TAG = "ota";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static ota_status_t status; /* guarded by lock */
static bool busy;           /* guarded by lock */
static char image_url[512]; /* written by a check, read by the install that follows */
static int64_t next_check_us = FIRST_CHECK_US;

static void publish(ota_state_t state, const char *error)
{
    portENTER_CRITICAL(&lock);
    status.state = state;
    strlcpy(status.error, error ? error : "", sizeof(status.error));
    busy = state == OTA_CHECKING || state == OTA_DOWNLOADING || state == OTA_RESTARTING;
    portEXIT_CRITICAL(&lock);
}

/* GitHub answers with long signed redirect addresses, hence the generous buffers. */
static esp_http_client_config_t http_config(const char *url)
{
    const char *ca = settings_store_get_ca(SETTINGS_CA_UPDATE);
    return (esp_http_client_config_t){
        .url = url,
        .cert_pem = ca,
        .crt_bundle_attach = ca ? NULL : esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,
        .max_redirection_count = 5,
    };
}

typedef struct {
    char text[MANIFEST_LIMIT + 1];
    size_t length;
} manifest_t;

static esp_err_t collect(esp_http_client_event_t *event)
{
    manifest_t *manifest = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && esp_http_client_get_status_code(event->client) == 200) {
        if (manifest->length + event->data_len > MANIFEST_LIMIT) return ESP_FAIL;
        memcpy(manifest->text + manifest->length, event->data, event->data_len);
        manifest->length += event->data_len;
    }
    return ESP_OK;
}

static void run_check(void)
{
    static manifest_t manifest; /* one operation at a time */
    memset(&manifest, 0, sizeof(manifest));
    esp_http_client_config_t config = http_config(settings_store_get_update_url());
    config.event_handler = collect;
    config.user_data = &manifest;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    const esp_err_t err = client ? esp_http_client_perform(client) : ESP_ERR_NO_MEM;
    const int code = client ? esp_http_client_get_status_code(client) : 0;
    if (client) esp_http_client_cleanup(client);
    if (err != ESP_OK || code != 200) {
        char message[64];
        if (err != ESP_OK) snprintf(message, sizeof(message), "Server unreachable (%s)", esp_err_to_name(err));
        else snprintf(message, sizeof(message), "No release found (HTTP %d)", code);
        publish(OTA_FAILED, message);
        return;
    }

    cJSON *root = cJSON_Parse(manifest.text);
    const char *version = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "version"));
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "url"));
    if (!version || strlen(version) >= sizeof(status.available) || !url || strncmp(url, "https://", 8) ||
        strlen(url) >= sizeof(image_url)) {
        publish(OTA_FAILED, "Invalid release manifest");
    } else {
        const bool newer = ota_version_is_newer(version, status.current);
        strlcpy(image_url, url, sizeof(image_url));
        portENTER_CRITICAL(&lock);
        strlcpy(status.available, newer ? version : "", sizeof(status.available));
        portEXIT_CRITICAL(&lock);
        publish(newer ? OTA_AVAILABLE : OTA_UP_TO_DATE, NULL);
        ESP_LOGI(TAG, "Latest release %s, running %s", version, status.current);
    }
    cJSON_Delete(root);
}

static void run_install(void)
{
    esp_http_client_config_t http = http_config(image_url);
    const esp_https_ota_config_t config = {.http_config = &http};
    esp_https_ota_handle_t handle = NULL;
    esp_err_t err = esp_https_ota_begin(&config, &handle);
    esp_app_desc_t incoming;
    if (err == ESP_OK) err = esp_https_ota_get_img_desc(handle, &incoming);
    if (err == ESP_OK && strcmp(incoming.project_name, esp_app_get_description()->project_name)) {
        err = ESP_ERR_INVALID_VERSION; /* some other program's image */
    }
    while (err == ESP_OK || err == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        err = esp_https_ota_perform(handle);
        const int size = esp_https_ota_get_image_size(handle);
        if (size > 0) {
            portENTER_CRITICAL(&lock);
            status.progress = (int)(100LL * esp_https_ota_get_image_len_read(handle) / size);
            portEXIT_CRITICAL(&lock);
        }
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;
    }
    if (err == ESP_OK && !esp_https_ota_is_complete_data_received(handle)) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) {
        err = esp_https_ota_finish(handle); /* checks the signature, then selects the new image */
    } else if (handle) {
        esp_https_ota_abort(handle);
    }
    if (err != ESP_OK) {
        char message[64];
        snprintf(message, sizeof(message), "%s (%s)",
                 err == ESP_ERR_OTA_VALIDATE_FAILED ? "Image rejected: bad signature" : "Install failed",
                 esp_err_to_name(err));
        ESP_LOGE(TAG, "%s", message);
        publish(OTA_FAILED, message);
        return;
    }
    publish(OTA_RESTARTING, NULL);
    ESP_LOGI(TAG, "Update installed, restarting");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static void worker(void *arg)
{
    if (arg) run_install();
    else run_check();
    vTaskDelete(NULL);
}

/* The task, and its internal-RAM stack, exist only while an operation runs. */
static bool start(bool install)
{
    wifi_service_snapshot_t wifi;
    wifi_service_get_snapshot(&wifi);
    if (!settings_store_get_update_url()[0] || wifi.state != WIFI_SERVICE_CONNECTED) return false;
    portENTER_CRITICAL(&lock);
    const bool allowed = !busy && (!install || status.available[0]);
    if (allowed) {
        busy = true;
        status.state = install ? OTA_DOWNLOADING : OTA_CHECKING;
        status.progress = 0;
        status.error[0] = '\0';
    }
    portEXIT_CRITICAL(&lock);
    if (allowed && xTaskCreate(worker, "ota", 8192, install ? (void *)1 : NULL, 3, NULL) != pdPASS) {
        publish(OTA_FAILED, "Not enough memory");
        return false;
    }
    return allowed;
}

bool ota_service_check(void) { return start(false); }
bool ota_service_install(void) { return start(true); }

void ota_service_get_status(ota_status_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = status;
    portEXIT_CRITICAL(&lock);
    if (!settings_store_get_update_url()[0]) out->state = OTA_NOT_CONFIGURED;
    else if (out->state == OTA_NOT_CONFIGURED) out->state = OTA_IDLE;
}

const char *ota_service_state_name(ota_state_t state)
{
    static const char *const names[] = {"not_configured", "idle", "checking", "up_to_date",
                                        "available", "downloading", "restarting", "failed"};
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "unknown";
}

void ota_service_init(void)
{
    strlcpy(status.current, esp_app_get_description()->version, sizeof(status.current));
    esp_ota_img_states_t image_state;
    status.pending_verify = esp_ota_get_state_partition(esp_ota_get_running_partition(), &image_state) == ESP_OK &&
                            image_state == ESP_OTA_IMG_PENDING_VERIFY;
    const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();
    esp_app_desc_t description;
    if (invalid && esp_ota_get_partition_description(invalid, &description) == ESP_OK) {
        strlcpy(status.rolled_back, description.version, sizeof(status.rolled_back));
    }
    if (status.pending_verify) ESP_LOGW(TAG, "New image %s is on probation", status.current);
}

void ota_service_tick(bool network_healthy)
{
    const int64_t now = esp_timer_get_time();
    if (status.pending_verify) {
        if (network_healthy) {
            if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
                ESP_LOGI(TAG, "New image confirmed");
                portENTER_CRITICAL(&lock);
                status.pending_verify = false;
                portEXIT_CRITICAL(&lock);
            }
        } else if (now > PROBATION_US) {
            ESP_LOGE(TAG, "New image never reached the network; rolling back");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        return;
    }
    if (now >= next_check_us && ota_service_check()) next_check_us = now + CHECK_PERIOD_US;
}
