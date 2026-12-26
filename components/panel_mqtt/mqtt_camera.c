/* Cameras: on-demand stills streamed to the SD card (one capture at a time across all cameras),
 * per-camera availability, and the front-door camera's privacy switch and device state. */
#include "panel_mqtt_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "storage_service.h"

#define CAMERA_COMMAND_TOPIC "panel/v1/command/camera/snapshot"
#define CAMERA_PRIVACY_COMMAND_TOPIC "panel/v1/command/camera/privacy"
#define IMAGE_LIMIT (512 * 1024)
#define THUMB_SUFFIX "-thumb"
#define THUMB_LIMIT (64 * 1024)

static const char *const camera_names[PANEL_CAM_COUNT] = {
    [PANEL_CAM_FRONT_DOOR] = "front-door",
    [PANEL_CAM_PRINTER] = "printer",
};

const char *panel_mqtt_camera_name(panel_camera_id_t camera)
{
    return (unsigned)camera < PANEL_CAM_COUNT ? camera_names[camera] : NULL;
}

static int camera_index(const char *name, size_t length)
{
    for (int i = 0; i < PANEL_CAM_COUNT; ++i) {
        if (length == strlen(camera_names[i]) && !memcmp(name, camera_names[i], length)) return i;
    }
    return -1;
}

static bool capture_in_progress(panel_camera_status_t status)
{
    return status == PANEL_CAMERA_QUEUED || status == PANEL_CAMERA_CAPTURING ||
           status == PANEL_CAMERA_RECEIVING;
}

bool panel_mqtt_capture_busy(const panel_mqtt_state_t *state)
{
    for (int i = 0; i < PANEL_CAM_COUNT; ++i) {
        if (capture_in_progress(state->captures[i].status)) return true;
    }
    return false;
}

typedef struct {
    storage_snapshot_writer_t *writer;
    char request_id[9];
    char camera_id[33]; /* as on the wire: "<camera>" or "<camera>-thumb" */
    char capture_id[17];
    bool thumb;         /* the small grid image: stored beside the still, no capture status */
    int total_length;
    int received_length;
} camera_receive_t;
static camera_receive_t camera_receive; /* only the MQTT event task uses it */

static void camera_set_status(const char *request_id, panel_camera_status_t status,
                              const char *capture_id, const char *error);

static bool valid_camera_ip(const char *value)
{
    if (!value || !value[0] || strlen(value) >= 16) {
        return false;
    }
    unsigned octets = 0;
    const char *start = value;
    for (const char *p = value; ; ++p) {
        if (*p == '.' || *p == '\0') {
            if (p == start || ++octets > 4) {
                return false;
            }
            unsigned number = 0;
            for (const char *digit = start; digit < p; ++digit) {
                if (*digit < '0' || *digit > '9') {
                    return false;
                }
                number = number * 10 + (unsigned)(*digit - '0');
            }
            if (number > 255) {
                return false;
            }
            if (*p == '\0') {
                return octets == 4;
            }
            start = p + 1;
        }
    }
}

static void update_camera_state(const cJSON *root)
{
    bool privacy_available = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "privacy_available"));
    bool privacy_enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "privacy_enabled"));
    const cJSON *battery_value = cJSON_GetObjectItemCaseSensitive(root, "battery_percent");
    const cJSON *rssi_value = cJSON_GetObjectItemCaseSensitive(root, "rssi_dbm");
    bool battery_available = cJSON_IsNumber(battery_value) && battery_value->valuedouble >= 0 &&
                             battery_value->valuedouble <= 100;
    bool signal_available = cJSON_IsNumber(rssi_value) && rssi_value->valuedouble >= -127 &&
                            rssi_value->valuedouble <= 0;
    const char *ip = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ip"));

    portENTER_CRITICAL(&panel_state_lock);
    panel_state.captures[PANEL_CAM_FRONT_DOOR].availability =
        privacy_available ? PANEL_CAM_ONLINE : PANEL_CAM_OFFLINE;
    panel_state.camera.privacy_available = privacy_available;
    panel_state.camera.privacy_enabled = privacy_available && privacy_enabled;
    panel_state.camera.battery_available = battery_available;
    panel_state.camera.battery_percent = battery_available ? (int)battery_value->valuedouble : 0;
    panel_state.camera.signal_available = signal_available;
    panel_state.camera.rssi_dbm = signal_available ? (int)rssi_value->valuedouble : 0;
    if (valid_camera_ip(ip)) {
        strlcpy(panel_state.camera.ip, ip, sizeof(panel_state.camera.ip));
    } else {
        panel_state.camera.ip[0] = '\0';
    }
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_request_camera_snapshot(panel_camera_id_t camera, uint32_t id)
{
    if (!id || (unsigned)camera >= PANEL_CAM_COUNT || !storage_service_is_ready()) {
        return false;
    }
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    if (!snapshot.connected || !snapshot.gateway_online || panel_mqtt_capture_busy(&snapshot) ||
        snapshot.captures[camera].availability != PANEL_CAM_ONLINE) {
        return false;
    }
    if (camera == PANEL_CAM_FRONT_DOOR &&
        (!snapshot.camera.privacy_available || snapshot.camera.privacy_enabled)) {
        return false;
    }

    char request_id[9];
    snprintf(request_id, sizeof(request_id), "%08" PRIx32, id);
    portENTER_CRITICAL(&panel_state_lock);
    panel_capture_t *capture = &panel_state.captures[camera];
    capture->status = PANEL_CAMERA_QUEUED;
    capture->error[0] = '\0';
    strlcpy(capture->request_id, request_id, sizeof(capture->request_id));
    portEXIT_CRITICAL(&panel_state_lock);
    if (!panel_command_send(CAMERA_COMMAND_TOPIC, "{\"id\":\"%s\",\"camera\":\"%s\"}", request_id,
                            camera_names[camera])) {
        camera_set_status(request_id, PANEL_CAMERA_FAILED, NULL, "queue_full");
        return false;
    }
    return true;
}

bool panel_mqtt_set_camera_privacy(uint32_t id, bool enabled)
{
    if (!id) {
        return false;
    }
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    if (!snapshot.connected || !snapshot.gateway_online || !snapshot.camera.privacy_available ||
        (snapshot.camera.privacy_request_id != snapshot.camera.privacy_response_id &&
         snapshot.camera.privacy_request_id != 0)) {
        return false;
    }

    portENTER_CRITICAL(&panel_state_lock);
    panel_state.camera.privacy_request_id = id;
    panel_state.camera.privacy_response_confirmed = false;
    portEXIT_CRITICAL(&panel_state_lock);
    if (!panel_command_send(CAMERA_PRIVACY_COMMAND_TOPIC, "{\"id\":\"%08" PRIx32 "\",\"enabled\":%s}", id,
                            enabled ? "true" : "false")) {
        portENTER_CRITICAL(&panel_state_lock);
        panel_state.camera.privacy_response_id = id;
        panel_state.camera.privacy_response_confirmed = false;
        portEXIT_CRITICAL(&panel_state_lock);
        return false;
    }
    return true;
}

static void camera_set_status(const char *request_id, panel_camera_status_t status,
                              const char *capture_id, const char *error)
{
    portENTER_CRITICAL(&panel_state_lock);
    panel_capture_t *capture = NULL;
    for (int i = 0; i < PANEL_CAM_COUNT && request_id; ++i) {
        if (!strcmp(panel_state.captures[i].request_id, request_id)) capture = &panel_state.captures[i];
    }
    if (!capture) { /* a response to a request this panel no longer tracks */
        portEXIT_CRITICAL(&panel_state_lock);
        return;
    }
    capture->status = status;
    if (capture_id) {
        strlcpy(capture->capture_id, capture_id, sizeof(capture->capture_id));
    }
    if (error) {
        strlcpy(capture->error, error, sizeof(capture->error));
    } else {
        capture->error[0] = '\0';
    }
    portEXIT_CRITICAL(&panel_state_lock);
}

static bool valid_camera_id(const char *value)
{
    if (!value || !value[0] || strlen(value) > 32) {
        return false;
    }
    for (const char *p = value; *p; ++p) {
        if (!( (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
               *p == '-' || *p == '_' )) {
            return false;
        }
    }
    return true;
}

static bool valid_capture_id(const char *value)
{
    if (!value || strlen(value) != 16 || value[8] != 'T' || value[15] != 'Z') {
        return false;
    }
    for (size_t i = 0; i < 15; ++i) {
        if (i != 8 && (value[i] < '0' || value[i] > '9')) {
            return false;
        }
    }
    return true;
}

static bool parse_camera_image_topic(esp_mqtt_event_handle_t event, camera_receive_t *result)
{
    const size_t prefix_length = strlen(PANEL_CAMERA_IMAGE_PREFIX);
    if (!event->topic || event->topic_len <= prefix_length || event->topic_len >= 128 ||
        memcmp(event->topic, PANEL_CAMERA_IMAGE_PREFIX, prefix_length)) {
        return false;
    }
    char topic[128];
    memcpy(topic, event->topic, event->topic_len);
    topic[event->topic_len] = '\0';
    int consumed = 0;
    if (sscanf(topic + prefix_length, "%32[^/]/%8[^/]/%16[^/]%n",
               result->camera_id, result->request_id, result->capture_id, &consumed) != 3 ||
        consumed != (int)(event->topic_len - prefix_length) ||
        !valid_camera_id(result->camera_id) ||
        !panel_valid_request_id(result->request_id) ||
        !valid_capture_id(result->capture_id)) {
        return false;
    }
    return true;
}

static void abort_camera_receive(const char *reason)
{
    if (camera_receive.writer) {
        char request_id[sizeof(camera_receive.request_id)];
        strlcpy(request_id, camera_receive.request_id, sizeof(request_id));
        const bool thumb = camera_receive.thumb;
        storage_snapshot_abort(camera_receive.writer);
        memset(&camera_receive, 0, sizeof(camera_receive));
        if (!thumb) camera_set_status(request_id, PANEL_CAMERA_FAILED, NULL, reason);
    }
}

bool panel_camera_receive_image(esp_mqtt_event_handle_t event)
{
    bool has_camera_topic = event->topic && event->topic_len >= strlen(PANEL_CAMERA_IMAGE_PREFIX) &&
                            !memcmp(event->topic, PANEL_CAMERA_IMAGE_PREFIX, strlen(PANEL_CAMERA_IMAGE_PREFIX));
    if (event->current_data_offset == 0 && has_camera_topic) {
        if (camera_receive.writer) {
            abort_camera_receive("interrupted");
        }
        camera_receive_t incoming = {0};
        if (!parse_camera_image_topic(event, &incoming) || event->total_data_len < 4 ||
            event->total_data_len > IMAGE_LIMIT || event->data_len < 0 ||
            event->data_len > event->total_data_len) {
            return true;
        }
        size_t name_length = strlen(incoming.camera_id);
        const size_t suffix = strlen(THUMB_SUFFIX);
        incoming.thumb = name_length > suffix && !strcmp(incoming.camera_id + name_length - suffix, THUMB_SUFFIX);
        if (incoming.thumb) name_length -= suffix;
        const int camera = camera_index(incoming.camera_id, name_length);
        if (incoming.thumb && event->total_data_len > THUMB_LIMIT) return true;
        panel_mqtt_state_t snapshot = panel_mqtt_state();
        if (camera < 0 || strcmp(snapshot.captures[camera].request_id, incoming.request_id) ||
            (snapshot.captures[camera].status != PANEL_CAMERA_QUEUED &&
             snapshot.captures[camera].status != PANEL_CAMERA_CAPTURING)) {
            return true;
        }
        esp_err_t err = storage_snapshot_begin(incoming.camera_id, incoming.capture_id,
                                               &incoming.writer);
        if (err != ESP_OK) {
            if (!incoming.thumb) {
                camera_set_status(incoming.request_id, PANEL_CAMERA_FAILED, NULL, "sd_write_failed");
            }
            return true;
        }
        incoming.total_length = event->total_data_len;
        camera_receive = incoming;
        if (!incoming.thumb) {
            camera_set_status(camera_receive.request_id, PANEL_CAMERA_RECEIVING,
                              camera_receive.capture_id, NULL);
        }
    } else if (!camera_receive.writer) {
        return false;
    }

    if (!camera_receive.writer) {
        return true;
    }
    if (event->current_data_offset != camera_receive.received_length || event->data_len < 0 ||
        event->data_len > camera_receive.total_length - camera_receive.received_length) {
        abort_camera_receive("invalid_chunk");
        return true;
    }
    esp_err_t err = storage_snapshot_write(camera_receive.writer, event->data,
                                           (size_t)event->data_len);
    if (err != ESP_OK) {
        abort_camera_receive(err == ESP_ERR_INVALID_SIZE ? "image_too_large" : "sd_write_failed");
        return true;
    }
    camera_receive.received_length += event->data_len;
    if (camera_receive.received_length == camera_receive.total_length) {
        char request_id[sizeof(camera_receive.request_id)];
        char capture_id[sizeof(camera_receive.capture_id)];
        storage_snapshot_writer_t *writer = camera_receive.writer;
        strlcpy(request_id, camera_receive.request_id, sizeof(request_id));
        strlcpy(capture_id, camera_receive.capture_id, sizeof(capture_id));
        const bool thumb = camera_receive.thumb;
        memset(&camera_receive, 0, sizeof(camera_receive));
        err = storage_snapshot_finish(writer);
        if (!thumb) { /* the full still ends the capture; a lost thumbnail only costs the tile picture */
            camera_set_status(request_id, err == ESP_OK ? PANEL_CAMERA_SAVED : PANEL_CAMERA_FAILED,
                              err == ESP_OK ? capture_id : NULL,
                              err == ESP_OK ? NULL : "invalid_or_unwritable_jpeg");
        }
        ESP_LOGI("panel_mqtt", "Camera %s %s (%s)", thumb ? "thumbnail" : "snapshot",
                 err == ESP_OK ? "stored" : "rejected", err == ESP_OK ? "ok" : "storage error");
    }
    return true;
}

static void update_camera_response(const cJSON *root)
{
    const char *request_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    const char *error = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "error"));
    if (!panel_valid_request_id(request_id) || !status) {
        return;
    }
    if (!strcmp(status, "capturing")) {
        camera_set_status(request_id, PANEL_CAMERA_CAPTURING, NULL, NULL);
    } else if (!strcmp(status, "not_configured") || !strcmp(status, "camera_unavailable") ||
               !strcmp(status, "clock_unsynced") || !strcmp(status, "busy") ||
               !strcmp(status, "failed")) {
        camera_set_status(request_id, PANEL_CAMERA_FAILED, NULL, error ? error : status);
    }
}

static void update_camera_privacy_response(const cJSON *root)
{
    const char *request_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (!panel_valid_request_id(request_id) || !status) {
        return;
    }
    uint32_t request = strtoul(request_id, NULL, 16);
    portENTER_CRITICAL(&panel_state_lock);
    if (panel_state.camera.privacy_request_id == request) {
        panel_state.camera.privacy_response_id = panel_state.camera.privacy_request_id;
        panel_state.camera.privacy_response_confirmed = !strcmp(status, "confirmed");
    }
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_camera_disconnected(void)
{
    abort_camera_receive("mqtt_disconnected");
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    for (int i = 0; i < PANEL_CAM_COUNT; ++i) {
        if (capture_in_progress(snapshot.captures[i].status)) {
            camera_set_status(snapshot.captures[i].request_id, PANEL_CAMERA_FAILED, NULL,
                              "mqtt_disconnected");
        }
    }
}

/* panel/v1/state/camera/<id>: the front door reports its device state; every other camera only
 * says whether it can take a still right now. */
static void on_camera_state(const char *level, size_t length, const cJSON *root, bool retained)
{
    const int camera = camera_index(level, length);
    if (camera == PANEL_CAM_FRONT_DOOR) {
        update_camera_state(root);
    } else if (camera >= 0) {
        const cJSON *online = cJSON_GetObjectItemCaseSensitive(root, "online");
        if (!cJSON_IsBool(online)) return;
        portENTER_CRITICAL(&panel_state_lock);
        panel_state.captures[camera].availability = cJSON_IsTrue(online) ? PANEL_CAM_ONLINE : PANEL_CAM_OFFLINE;
        portEXIT_CRITICAL(&panel_state_lock);
    }
}

#define ROUTE(name, body)                                                                          \
    static void name(const char *level, size_t length, const cJSON *root, bool retained)           \
    {                                                                                              \
        body;                                                                                      \
    }
ROUTE(on_response, update_camera_response(root))
ROUTE(on_privacy, update_camera_privacy_response(root))

const panel_route_t panel_camera_routes[] = {
    {"panel/v1/state/camera/+", 1, false, on_camera_state},
    {"panel/v1/response/camera", 0, true, on_response},
    {"panel/v1/response/camera/privacy", 0, true, on_privacy},
    {0},
};
