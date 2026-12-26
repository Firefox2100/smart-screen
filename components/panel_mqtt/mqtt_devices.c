/* Monitored devices: the unified summary and gauge history topics. */
#include "panel_mqtt_internal.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

/* About 6 KB in all, so it lives in PSRAM; allocated with the first message (the MQTT task is the
 * only writer). Guarded by panel_state_lock. */
static panel_device_t *devices;
static panel_history_t *histories;

static bool ensure_storage(void)
{
    if (!devices) devices = heap_caps_calloc(PANEL_DEVICE_COUNT, sizeof(*devices), MALLOC_CAP_SPIRAM);
    if (!histories) histories = heap_caps_calloc(PANEL_DEVICE_COUNT, sizeof(*histories), MALLOC_CAP_SPIRAM);
    return devices && histories;
}

static const char *const device_ids[PANEL_DEVICE_COUNT] = {
    "home-server", "ai-pc", "nas", "ups", "asa", "pihole", "router", "printer",
};

bool panel_mqtt_device_is_stale(const panel_device_t *device, bool online)
{
    if (!online || device->status != PANEL_DEVICE_ONLINE) return true;
    time_t now = time(NULL);
    if (now >= WALL_CLOCK_SET && device->observed) {
        double age = difftime(now, device->observed);
        return age < -5 || age > 180;
    }
    return device->live_received_us == 0 ||
           esp_timer_get_time() - device->live_received_us > 90000000;
}

void panel_mqtt_get_device(panel_device_id_t id, panel_device_t *out)
{
    if ((unsigned)id >= PANEL_DEVICE_COUNT || !devices) {
        memset(out, 0, sizeof(*out));
        return;
    }
    portENTER_CRITICAL(&panel_state_lock);
    *out = devices[id];
    portEXIT_CRITICAL(&panel_state_lock);
}

/* Parse the unified summary documented in services/panel-gateway/devices.py. */
static void update_device(panel_device_id_t id, const cJSON *root, bool retained)
{
    if (!ensure_storage()) return;
    panel_device_t device = {0};
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (status && !strcmp(status, "online")) device.status = PANEL_DEVICE_ONLINE;
    else if (status && !strcmp(status, "stale")) device.status = PANEL_DEVICE_STALE;
    else if (status && !strcmp(status, "offline")) device.status = PANEL_DEVICE_OFFLINE;
    else return;
    panel_json_timestamp(root, &device.observed);
    const char *level = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "level"));
    if (level && !strcmp(level, "warn")) device.level = PANEL_LEVEL_WARN;
    else if (level && !strcmp(level, "bad")) device.level = PANEL_LEVEL_BAD;
    else if (level && !strcmp(level, "idle")) device.level = PANEL_LEVEL_IDLE;
    panel_json_string(cJSON_GetObjectItemCaseSensitive(root, "headline"), device.headline,
                sizeof(device.headline));

    const cJSON *gauges = cJSON_GetObjectItemCaseSensitive(root, "gauges");
    const cJSON *item;
    cJSON_ArrayForEach(item, gauges) {
        if (device.gauge_count >= PANEL_GAUGE_MAX) break;
        panel_gauge_t *gauge = &device.gauges[device.gauge_count];
        if (!cJSON_IsObject(item) ||
            !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "label"), gauge->label,
                         sizeof(gauge->label))) {
            continue;
        }
        double value = 0;
        gauge->available = panel_json_number(item, "value", 0, 100, &value);
        gauge->percent = (float)value;
        const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "kind"));
        gauge->invert = kind && !strcmp(kind, "level");
        gauge->neutral = kind && !strcmp(kind, "progress");
        double warn, bad;
        gauge->warn = panel_json_number(item, "warn", 0, 100, &warn) ? (float)warn
                                                              : (gauge->invert ? 30 : 80);
        gauge->bad = panel_json_number(item, "bad", 0, 100, &bad) ? (float)bad
                                                            : (gauge->invert ? 15 : 90);
        device.gauge_count++;
    }

    const cJSON *facts = cJSON_GetObjectItemCaseSensitive(root, "facts");
    cJSON_ArrayForEach(item, facts) {
        if (device.fact_count >= PANEL_FACT_MAX) break;
        panel_fact_t *fact = &device.facts[device.fact_count];
        if (cJSON_IsArray(item) && cJSON_GetArraySize(item) == 2 &&
            panel_json_string(cJSON_GetArrayItem(item, 0), fact->label, sizeof(fact->label)) &&
            panel_json_string(cJSON_GetArrayItem(item, 1), fact->value, sizeof(fact->value))) {
            device.fact_count++;
        }
    }
    if (!retained) device.live_received_us = esp_timer_get_time();
    portENTER_CRITICAL(&panel_state_lock);
    devices[id] = device;
    portEXIT_CRITICAL(&panel_state_lock);
}

static void update_history(panel_device_id_t id, const cJSON *root)
{
    if (!ensure_storage()) return;
    panel_history_t history = {0};
    double step;
    if (!panel_json_number(root, "step", 1, 86400, &step)) return;
    history.step_seconds = (uint16_t)step;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "series")) {
        if (history.series_count >= PANEL_GAUGE_MAX) break;
        panel_series_t *series = &history.series[history.series_count];
        const cJSON *points = cJSON_GetObjectItemCaseSensitive(item, "points");
        if (!cJSON_IsObject(item) || !cJSON_IsArray(points) ||
            !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "label"), series->label,
                         sizeof(series->label))) {
            continue;
        }
        memset(series->points, PANEL_HISTORY_NONE, sizeof(series->points));
        const int count = cJSON_GetArraySize(points);
        /* Keep the newest PANEL_HISTORY_POINTS, right-aligned so the last point is "now". */
        for (int i = 0; i < count && i < 4 * PANEL_HISTORY_POINTS; ++i) {
            const int slot = i - (count - PANEL_HISTORY_POINTS);
            const cJSON *point = cJSON_GetArrayItem(points, i);
            if (slot < 0 || slot >= PANEL_HISTORY_POINTS || !cJSON_IsNumber(point)) continue;
            if (point->valuedouble >= 0 && point->valuedouble <= 100) {
                series->points[slot] = (uint8_t)(point->valuedouble + 0.5);
            }
        }
        history.series_count++;
    }
    portENTER_CRITICAL(&panel_state_lock);
    history.revision = histories[id].revision + 1;
    histories[id] = history;
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_mqtt_get_history(panel_device_id_t id, panel_history_t *out)
{
    if ((unsigned)id >= PANEL_DEVICE_COUNT || !histories) {
        memset(out, 0, sizeof(*out));
        return;
    }
    portENTER_CRITICAL(&panel_state_lock);
    *out = histories[id];
    portEXIT_CRITICAL(&panel_state_lock);
}

int32_t panel_mqtt_device_age_seconds(const panel_device_t *device)
{
    return panel_age_seconds(device->observed);
}

static int device_index(const char *id, size_t length)
{
    for (unsigned i = 0; i < PANEL_DEVICE_COUNT; ++i) {
        if (length == strlen(device_ids[i]) && !memcmp(id, device_ids[i], length)) return (int)i;
    }
    return -1;
}

static void on_state(const char *level, size_t length, const cJSON *root, bool retained)
{
    const int index = device_index(level, length);
    if (index >= 0) update_device((panel_device_id_t)index, root, retained);
}

static void on_history(const char *level, size_t length, const cJSON *root, bool retained)
{
    const int index = device_index(level, length);
    if (index >= 0) update_history((panel_device_id_t)index, root);
}

const panel_route_t panel_device_routes[] = {
    {"panel/v1/state/devices/+", 1, false, on_state},
    {"panel/v1/state/devices/+/history", 1, false, on_history},
    {0},
};
