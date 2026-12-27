/* Home page state and commands: room climate, lights and heating. */
#include "panel_mqtt_internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

#define LIGHT_COMMAND_TOPIC "panel/v1/command/light"
#define HEATING_COMMAND_TOPIC "panel/v1/command/heating"

static const char *const light_ids[] = {"bedroom", "living_room"};

static panel_reading_t parse_reading(const cJSON *root, const char *name, bool temperature)
{
    const cJSON *reading = cJSON_GetObjectItemCaseSensitive(root, name);
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reading, "status"));
    const char *unit = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reading, "unit"));
    const char *stamp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reading, "observed_at"));
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(reading, "value");
    panel_reading_t result = {0};
    if (!status || !unit || !stamp || !cJSON_IsNumber(value) || !isfinite(value->valuedouble)) {
        return result;
    }
    if (strcmp(status, "fresh") && strcmp(status, "stale")) {
        return result;
    }
    if (temperature ? (strcmp(unit, "°C") && strcmp(unit, "°F")) : strcmp(unit, "%")) {
        return result;
    }
    struct tm timestamp = {0};
    const char *tail = strptime(stamp, "%Y-%m-%dT%H:%M:%S", &timestamp);
    if (!tail || strcmp(tail, "+00:00")) {
        return result;
    }
    result.observed = panel_timegm(&timestamp);
    result.valid = true;
    result.stale = !strcmp(status, "stale");
    result.value = value->valuedouble;
    strlcpy(result.unit, unit, sizeof(result.unit));
    return result;
}

static void update_lights(const cJSON *root, bool retained)
{
    for (unsigned i = 0; i < PANEL_LIGHT_COUNT; ++i) {
        const cJSON *light = cJSON_GetObjectItemCaseSensitive(root, light_ids[i]);
        const char *stamp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(light, "observed_at"));
        struct tm timestamp = {0};
        const char *tail = stamp ? strptime(stamp, "%Y-%m-%dT%H:%M:%S", &timestamp) : NULL;
        panel_reading_t freshness = {
            .valid = tail && !strcmp(tail, "+00:00") &&
                     cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(light, "available")),
            .live_received_us = retained ? 0 : esp_timer_get_time(),
        };
        if (freshness.valid) {
            freshness.observed = panel_timegm(&timestamp);
        }
        bool on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(light, "on"));
        int brightness = panel_json_int(light, "brightness", 1, 100);
        int hue = panel_json_int(light, "hue", 0, 360);
        int saturation = panel_json_int(light, "saturation", 0, 100);
        const char *mode_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(light, "mode"));
        const panel_light_mode_t mode = !mode_text ? PANEL_LIGHT_MODE_UNKNOWN :
                                        !strcmp(mode_text, "white") ? PANEL_LIGHT_MODE_WHITE :
                                        !strcmp(mode_text, "color") ? PANEL_LIGHT_MODE_COLOR :
                                        PANEL_LIGHT_MODE_UNKNOWN;
        const int kelvin = panel_json_int(light, "kelvin", 1000, 12000);
        const int kelvin_min = panel_json_int(light, "kmin", 1000, 12000);
        const int kelvin_max = panel_json_int(light, "kmax", 1000, 12000);
        portENTER_CRITICAL(&panel_state_lock);
        panel_state.lights[i].freshness = freshness;
        panel_state.lights[i].on = on;
        panel_state.lights[i].brightness = brightness;
        panel_state.lights[i].hue = hue;
        panel_state.lights[i].saturation = saturation;
        panel_state.lights[i].mode = mode;
        panel_state.lights[i].kelvin = kelvin;
        panel_state.lights[i].kelvin_min = kelvin_min;
        panel_state.lights[i].kelvin_max = kelvin_max;
        portEXIT_CRITICAL(&panel_state_lock);
    }
}

static void update_light_result(const cJSON *root)
{
    const char *light = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "light"));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (!light || !id || !status || strlen(id) != 8 || strspn(id, "0123456789abcdef") != 8) {
        return;
    }
    for (unsigned i = 0; i < PANEL_LIGHT_COUNT; ++i) {
        if (!strcmp(light, light_ids[i])) {
            uint32_t request = strtoul(id, NULL, 16);
            portENTER_CRITICAL(&panel_state_lock);
            panel_state.lights[i].response_id = request;
            panel_state.lights[i].result = !strcmp(status, "confirmed") ?
                                     PANEL_LIGHT_CONFIRMED : PANEL_LIGHT_FAILED;
            portEXIT_CRITICAL(&panel_state_lock);
        }
    }
}

static int read_temperature(const cJSON *root, const char *name)
{
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsNumber(number) && number->valuedouble >= -500 &&
           number->valuedouble <= 1500 ? number->valueint : PANEL_TEMP_INVALID;
}

static void update_heating(const cJSON *root, bool retained)
{
    panel_heating_t heating = {0};
    const char *stamp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "observed_at"));
    const char *mode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "mode"));
    const char *action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "action"));
    struct tm timestamp = {0};
    const char *tail = stamp ? strptime(stamp, "%Y-%m-%dT%H:%M:%S", &timestamp) : NULL;
    heating.freshness.valid = tail && !strcmp(tail, "+00:00") && mode &&
                             cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "available"));
    if (heating.freshness.valid) {
        heating.freshness.observed = panel_timegm(&timestamp);
        heating.freshness.live_received_us = retained ? 0 : esp_timer_get_time();
        strlcpy(heating.mode, mode, sizeof(heating.mode));
        strlcpy(heating.action, action ? action : "", sizeof(heating.action));
        heating.current = read_temperature(root, "current");
        heating.target = read_temperature(root, "target");
        heating.min = read_temperature(root, "min");
        heating.max = read_temperature(root, "max");
    }
    portENTER_CRITICAL(&panel_state_lock);
    heating.response_id = panel_state.heating.response_id;
    heating.result = panel_state.heating.result;
    panel_state.heating = heating;
    portEXIT_CRITICAL(&panel_state_lock);
}

static void update_heating_result(const cJSON *root)
{
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (!id || !status || strlen(id) != 8 || strspn(id, "0123456789abcdef") != 8) {
        return;
    }
    uint32_t request = strtoul(id, NULL, 16);
    portENTER_CRITICAL(&panel_state_lock);
    panel_state.heating.response_id = request;
    panel_state.heating.result = !strcmp(status, "confirmed") ? PANEL_LIGHT_CONFIRMED : PANEL_LIGHT_FAILED;
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_send_heating(uint32_t id, int target)
{
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    panel_heating_t heating = snapshot.heating;
    bool online = snapshot.connected && snapshot.gateway_online;
    if (!heating.freshness.valid || panel_mqtt_reading_is_stale(heating.freshness, online) ||
        heating.min == PANEL_TEMP_INVALID || heating.max == PANEL_TEMP_INVALID ||
        target < heating.min || target > heating.max || target % 5 ||
        (strcmp(heating.mode, "heat") && strcmp(heating.mode, "auto"))) {
        return false;
    }
    return panel_command_send(HEATING_COMMAND_TOPIC, "{\"id\":\"%08" PRIx32 "\",\"target\":%d}", id, target);
}

bool panel_mqtt_send_light(unsigned index, uint32_t id, bool on, int brightness,
                          int hue, int saturation, int kelvin)
{
    if (index >= PANEL_LIGHT_COUNT) {
        return false;
    }
    char options[96] = "";
    if (brightness > 0) {
        snprintf(options, sizeof(options), ",\"brightness\":%d", brightness);
    }
    if (hue >= 0 && saturation >= 0) {
        size_t len = strlen(options);
        snprintf(options + len, sizeof(options) - len, ",\"hue\":%d,\"saturation\":%d",
                 hue, saturation);
    } else if (kelvin >= 1000) {
        size_t len = strlen(options);
        snprintf(options + len, sizeof(options) - len, ",\"kelvin\":%d", kelvin);
    }
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    return snapshot.connected && snapshot.gateway_online &&
           panel_command_send(LIGHT_COMMAND_TOPIC, "{\"id\":\"%08" PRIx32 "\",\"light\":\"%s\",\"on\":%s%s}",
                              id, light_ids[index], on ? "true" : "false", options);
}

static void update_climate(const cJSON *root, bool retained)
{
    panel_reading_t temperature = parse_reading(root, "temperature", true);
    panel_reading_t humidity = parse_reading(root, "humidity", false);
    if (!retained) {
        temperature.live_received_us = humidity.live_received_us = esp_timer_get_time();
    }
    portENTER_CRITICAL(&panel_state_lock);
    panel_state.temperature = temperature;
    panel_state.humidity = humidity;
    portEXIT_CRITICAL(&panel_state_lock);
}

#define ROUTE(name, body)                                                                          \
    static void name(const char *level, size_t length, const cJSON *root, bool retained)           \
    {                                                                                              \
        body;                                                                                      \
    }
ROUTE(on_climate, update_climate(root, retained))
ROUTE(on_lights, update_lights(root, retained))
ROUTE(on_light_result, update_light_result(root))
ROUTE(on_heating, update_heating(root, retained))
ROUTE(on_heating_result, update_heating_result(root))

const panel_route_t panel_home_routes[] = {
    {"panel/v1/state/climate/room", 1, false, on_climate},
    {"panel/v1/state/lights", 1, false, on_lights},
    {"panel/v1/response/light", 0, true, on_light_result},
    {"panel/v1/state/heating", 1, false, on_heating},
    {"panel/v1/response/heating", 0, true, on_heating_result},
    {0},
};
