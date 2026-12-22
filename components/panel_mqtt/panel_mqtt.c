/* Broker connection: stored settings, outgoing commands and incoming dispatch. */
#include "panel_mqtt_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "settings_store.h"

#define BROKER_NAMESPACE "panel_mqtt"
#define BROKER_KEY "config_v1"
#define AVAILABILITY_TOPIC "panel/v1/availability/gateway"
#define PAYLOAD_LIMIT 1024

typedef struct {
    const char *topic;
    char payload[192];
    int64_t queued_us;
} command_t;

static QueueHandle_t config_queue;
static QueueHandle_t command_queue;
static char broker_uri[192]; /* active broker URI for display; guarded by panel_state_lock */
static esp_mqtt_client_handle_t client;

static bool valid_config(const panel_broker_config_t *config);


static esp_err_t save_config(const panel_broker_config_t *config)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(BROKER_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, BROKER_KEY, config, sizeof(*config));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return err;
}

bool panel_command_send(const char *topic, const char *format, ...)
{
    command_t command = {.topic = topic, .queued_us = esp_timer_get_time()};
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(command.payload, sizeof(command.payload), format, arguments);
    va_end(arguments);
    return command_queue && length >= 0 && (size_t)length < sizeof(command.payload) &&
           xQueueSend(command_queue, &command, 0) == pdPASS;
}

static void mqtt_data(esp_mqtt_event_handle_t event)
{
    if (panel_camera_receive_image(event)) {
        return;
    }
    if (event->current_data_offset || event->total_data_len != event->data_len ||
        event->data_len < 0 || event->data_len > PAYLOAD_LIMIT) {
        return;
    }
    if (event->topic && event->topic_len == (int)strlen(AVAILABILITY_TOPIC) &&
        !memcmp(event->topic, AVAILABILITY_TOPIC, event->topic_len)) {
        panel_gateway_report(event->data_len == 6 && !memcmp(event->data, "online", 6));
        return;
    }
    const char *level;
    size_t level_length;
    const panel_route_t *route = panel_route_find(event->topic, (size_t)event->topic_len, &level, &level_length);
    if (!route || (route->live_only && event->retain)) {
        return;
    }
    static char payload[PAYLOAD_LIMIT + 1]; /* only the MQTT event task uses it */
    memcpy(payload, event->data, event->data_len);
    payload[event->data_len] = '\0';
    cJSON *root = cJSON_ParseWithOpts(payload, NULL, true);
    if (cJSON_IsObject(root)) {
        route->handle(level, level_length, root, event->retain);
    }
    cJSON_Delete(root);
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t event = data;
    if (id == MQTT_EVENT_CONNECTED) {
        esp_mqtt_client_subscribe(event->client, AVAILABILITY_TOPIC, 1);
        esp_mqtt_client_subscribe(event->client, PANEL_CAMERA_IMAGE_PREFIX "#", 0);
        panel_route_subscribe(event->client);
    } else if (id == MQTT_EVENT_DISCONNECTED) {
        panel_camera_disconnected();
    } else if (id == MQTT_EVENT_DATA) {
        mqtt_data(event);
        return;
    } else {
        return;
    }
    portENTER_CRITICAL(&panel_state_lock);
    panel_state.connected = id == MQTT_EVENT_CONNECTED;
    portEXIT_CRITICAL(&panel_state_lock);
    panel_gateway_reset();
}

static void mqtt_worker(void *arg)
{
    panel_broker_config_t config = {0};
    nvs_handle_t handle;
    bool loaded = false;
    if (nvs_open(BROKER_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        size_t length = sizeof(config);
        loaded = nvs_get_blob(handle, BROKER_KEY, &config, &length) == ESP_OK &&
                 length == sizeof(config) && valid_config(&config);
        nvs_close(handle);
    }
    for (;;) {
        if (loaded) {
            loaded = false;
            puts("MQTT stored settings loaded");
        } else {
            if (xQueueReceive(config_queue, &config, pdMS_TO_TICKS(100)) != pdPASS) {
                command_t command;
                if (xQueueReceive(command_queue, &command, 0) == pdPASS && client &&
                    panel_mqtt_state().connected && esp_timer_get_time() - command.queued_us < 2000000) {
                    esp_mqtt_client_publish(client, command.topic, command.payload, 0, 0, 0);
                }
                continue;
            }
            if (save_config(&config) != ESP_OK) {
                puts("MQTT save failed");
                continue;
            }
            puts("MQTT settings saved");
        }
        xQueueReset(command_queue);
        if (client) {
            esp_mqtt_client_destroy(client);
            client = NULL;
        }
        portENTER_CRITICAL(&panel_state_lock);
        panel_state = (panel_mqtt_state_t){.configured = true};
        portEXIT_CRITICAL(&panel_state_lock);
        panel_gateway_reset();

        portENTER_CRITICAL(&panel_state_lock);
        strlcpy(broker_uri, config.uri, sizeof(broker_uri));
        portEXIT_CRITICAL(&panel_state_lock);

        bool tls = !strncmp(config.uri, "mqtts://", 8) || !strncmp(config.uri, "wss://", 6);
        const char *ca = settings_store_get_ca(SETTINGS_CA_BROKER);
        const esp_mqtt_client_config_t mqtt_config = {
            .broker.address.uri = config.uri,
            /* A provisioned authority replaces the public ones for the broker. */
            .broker.verification.certificate = tls ? ca : NULL,
            .broker.verification.crt_bundle_attach = tls && !ca ? esp_crt_bundle_attach : NULL,
            .credentials.username = config.username,
            .credentials.authentication.password = config.password,
        };
        client = esp_mqtt_client_init(&mqtt_config);
        if (client && (esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event, NULL) != ESP_OK ||
                       esp_mqtt_client_start(client) != ESP_OK)) {
            esp_mqtt_client_destroy(client);
            client = NULL;
        }
    }
}

static bool valid_config(const panel_broker_config_t *config)
{
    if (!memchr(config->uri, 0, sizeof(config->uri)) ||
        !memchr(config->username, 0, sizeof(config->username)) ||
        !memchr(config->password, 0, sizeof(config->password))) {
        return false;
    }
    const char *host = strstr(config->uri, "://");
    if (!host || !host[3] || strpbrk(config->uri, " @\r\n\t") ||
        (strncmp(config->uri, "mqtt://", 7) && strncmp(config->uri, "mqtts://", 8) &&
         strncmp(config->uri, "ws://", 5) && strncmp(config->uri, "wss://", 6))) {
        return false;
    }
    return true;
}

void panel_mqtt_get_broker_uri(char *out, size_t size)
{
    if (!out || !size) {
        return;
    }
    portENTER_CRITICAL(&panel_state_lock);
    strlcpy(out, broker_uri, size);
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_configure(const panel_broker_config_t *config)
{
    return config_queue && valid_config(config) && xQueueSend(config_queue, config, 0) == pdPASS;
}

esp_err_t panel_mqtt_init(void)
{
    /* The panel clock and the gateway's observed_at values both use UTC. */
    if (setenv("TZ", "UTC0", 1) != 0) {
        return ESP_ERR_NO_MEM;
    }
    tzset();
    config_queue = xQueueCreate(1, sizeof(panel_broker_config_t));
    command_queue = xQueueCreate(PANEL_LIGHT_COUNT + 2, sizeof(command_t));
    if (!config_queue || !command_queue) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(mqtt_worker, "panel_mqtt", 4096, NULL, 4, NULL) != pdPASS) {
        vQueueDelete(config_queue);
        config_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_init();
    return ESP_OK;
}
