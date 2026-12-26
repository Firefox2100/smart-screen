/* Alerts raised by the gateway. */
#include "panel_mqtt_internal.h"

#include <inttypes.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"

#define ALERT_COMMAND_TOPIC "panel/v1/command/alerts"

/* About 0.7 KB, so it lives in PSRAM (internal RAM is nearly all spoken for); allocated with the
 * first list. Guarded by panel_state_lock. */
static panel_alerts_t *alerts;

static bool valid_id(const char *id)
{
    const size_t length = id ? strlen(id) : 0;
    if (!length || length >= sizeof(((panel_alert_t *)0)->id)) return false;
    for (size_t i = 0; i < length; ++i) {
        if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9') || id[i] == '-')) return false;
    }
    return true;
}

static bool parse_severity(const cJSON *item, panel_alert_severity_t *out)
{
    const char *text = cJSON_IsString(item) ? item->valuestring : "";
    if (!strcmp(text, "crit")) *out = PANEL_ALERT_CRIT;
    else if (!strcmp(text, "warn")) *out = PANEL_ALERT_WARN;
    else if (!strcmp(text, "info")) *out = PANEL_ALERT_INFO;
    else return false;
    return true;
}

static void update_alerts(const cJSON *root)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "alerts");
    if (!cJSON_IsArray(list)) return;
    if (!alerts) {
        alerts = heap_caps_calloc(1, sizeof(*alerts), MALLOC_CAP_SPIRAM);
        if (!alerts) return;
    }
    panel_alerts_t next = {.present = true};
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        if (next.count >= PANEL_ALERTS) break;
        panel_alert_t *alert = &next.items[next.count];
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(item, "at");
        if (!cJSON_IsObject(item) ||
            !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "id"), alert->id, sizeof(alert->id)) ||
            !valid_id(alert->id) ||
            !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "t"), alert->text, sizeof(alert->text)) ||
            !parse_severity(cJSON_GetObjectItemCaseSensitive(item, "sev"), &alert->severity)) {
            continue;
        }
        alert->at = cJSON_IsNumber(at) && at->valuedouble > WALL_CLOCK_SET && at->valuedouble < 4e9
                        ? (time_t)at->valuedouble : 0;
        next.count++;
    }
    portENTER_CRITICAL(&panel_state_lock);
    next.revision = alerts->revision + 1;
    *alerts = next;
    portEXIT_CRITICAL(&panel_state_lock);
    ESP_LOGI("mqtt_alerts", "alerts: %u active (revision %u)", (unsigned)next.count, (unsigned)next.revision);
}

void panel_mqtt_get_alerts(panel_alerts_t *out)
{
    portENTER_CRITICAL(&panel_state_lock);
    if (alerts) *out = *alerts;
    else memset(out, 0, sizeof(*out));
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_send_alert_dismiss(const char *id)
{
    if (id && !valid_id(id)) return false;
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    if (!snapshot.connected || !snapshot.gateway_online) return false;
    ESP_LOGI("mqtt_alerts", "dismissing %s", id ? id : "all");
    return panel_command_send(ALERT_COMMAND_TOPIC, "{\"id\":\"%08" PRIx32 "\",\"dismiss\":\"%s\"}",
                              esp_random(), id ? id : "all");
}

static void on_alerts(const char *level, size_t length, const cJSON *root, bool retained)
{
    update_alerts(root);
}

const panel_route_t panel_alert_routes[] = {
    {"panel/v1/state/alerts", 1, false, on_alerts},
    {0},
};
