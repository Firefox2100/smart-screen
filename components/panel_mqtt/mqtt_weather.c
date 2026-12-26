/* Weather summary: current conditions plus hourly and daily forecasts. */
#include "panel_mqtt_internal.h"

#include <math.h>
#include <string.h>

#include "esp_timer.h"

static panel_weather_t weather_state; /* guarded by panel_state_lock */

static const struct {
    const char *name;
    panel_wx_condition_t condition;
} conditions[] = {
    {"sunny", PANEL_WX_SUNNY},           {"clear-night", PANEL_WX_CLEAR_NIGHT},
    {"partlycloudy", PANEL_WX_PARTLY_CLOUDY}, {"cloudy", PANEL_WX_CLOUDY},
    {"rainy", PANEL_WX_RAIN},            {"pouring", PANEL_WX_POURING},
    {"snowy", PANEL_WX_SNOW},            {"snowy-rainy", PANEL_WX_SLEET},
    {"hail", PANEL_WX_SLEET},            {"lightning", PANEL_WX_STORM},
    {"lightning-rainy", PANEL_WX_STORM}, {"fog", PANEL_WX_FOG},
    {"windy", PANEL_WX_WINDY},           {"windy-variant", PANEL_WX_WINDY},
};

static panel_wx_condition_t parse_condition(const cJSON *object)
{
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, "c"));
    for (unsigned i = 0; name && i < sizeof(conditions) / sizeof(conditions[0]); ++i) {
        if (!strcmp(name, conditions[i].name)) return conditions[i].condition;
    }
    return PANEL_WX_UNKNOWN;
}

/* One character per hour, matching HOUR_CODES in the gateway's weather.py. */
static panel_wx_condition_t condition_from_code(char code)
{
    switch (code) {
    case 's': return PANEL_WX_SUNNY;
    case 'n': return PANEL_WX_CLEAR_NIGHT;
    case 'p': return PANEL_WX_PARTLY_CLOUDY;
    case 'c': return PANEL_WX_CLOUDY;
    case 'r': return PANEL_WX_RAIN;
    case 'R': return PANEL_WX_POURING;
    case 'w': return PANEL_WX_SNOW;
    case 'x': return PANEL_WX_SLEET;
    case 't': return PANEL_WX_STORM;
    case 'f': return PANEL_WX_FOG;
    case 'd': return PANEL_WX_WINDY;
    default: return PANEL_WX_UNKNOWN;
    }
}

static int16_t parse_temp(const cJSON *object, const char *key)
{
    double value;
    return panel_json_number(object, key, -90, 70, &value) ? (int16_t)lround(value * 10) : PANEL_WX_NONE;
}

static void parse_now(const cJSON *object, panel_wx_now_t *now)
{
    now->condition = parse_condition(object);
    now->temp = parse_temp(object, "t");
    now->feels = parse_temp(object, "feels");
    now->humidity = (int8_t)panel_json_int(object, "hum", 0, 100);
    now->wind = (int16_t)panel_json_int(object, "wind", 0, 500);
    now->gust = (int16_t)panel_json_int(object, "gust", 0, 500);
    now->uv = (int8_t)panel_json_int(object, "uv", 0, 20);
}

static void update_weather(const cJSON *root, bool retained)
{
    panel_weather_t weather = {0};
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (status && !strcmp(status, "online")) weather.status = PANEL_DEVICE_ONLINE;
    else if (status && !strcmp(status, "offline")) weather.status = PANEL_DEVICE_OFFLINE;
    else return;
    panel_json_timestamp(root, &weather.observed);
    const cJSON *now = cJSON_GetObjectItemCaseSensitive(root, "now");
    parse_now(now, &weather.now); /* a missing object parses as all unknown */

    /* Hours are parallel arrays from the local hour "h": temperatures, rain chances, one condition character. */
    const cJSON *hours = cJSON_GetObjectItemCaseSensitive(root, "hours");
    const int first = panel_json_int(hours, "h", 0, 23);
    const char *codes = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hours, "c"));
    const cJSON *temps = cJSON_GetObjectItemCaseSensitive(hours, "t");
    const cJSON *chances = cJSON_GetObjectItemCaseSensitive(hours, "p");
    const size_t hour_total = codes ? strlen(codes) : 0;
    for (size_t i = 0; first >= 0 && i < hour_total && i < PANEL_WEATHER_HOURS; ++i) {
        const cJSON *temp = cJSON_IsArray(temps) ? cJSON_GetArrayItem(temps, (int)i) : NULL;
        const cJSON *chance = cJSON_IsArray(chances) ? cJSON_GetArrayItem(chances, (int)i) : NULL;
        panel_wx_hour_t *hour = &weather.hours[weather.hour_count++];
        hour->condition = condition_from_code(codes[i]);
        hour->hour = (int8_t)((first + (int)i) % 24);
        hour->temp = cJSON_IsNumber(temp) && temp->valuedouble > -90 && temp->valuedouble < 70
                         ? (int16_t)lround(temp->valuedouble * 10) : PANEL_WX_NONE;
        hour->rain = cJSON_IsNumber(chance) && chance->valuedouble >= 0 && chance->valuedouble <= 100
                         ? (int8_t)chance->valueint : -1;
    }
    const cJSON *days = cJSON_GetObjectItemCaseSensitive(root, "days");
    const cJSON *item;
    cJSON_ArrayForEach(item, days) {
        panel_wx_day_t day = {.condition = parse_condition(item), .high = parse_temp(item, "hi"),
                              .low = parse_temp(item, "lo"), .rain = (int8_t)panel_json_int(item, "p", 0, 100)};
        if (!cJSON_IsObject(item) || !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "d"), day.name,
                                                        sizeof(day.name)) ||
            weather.day_count >= PANEL_WEATHER_DAYS) continue;
        weather.days[weather.day_count++] = day;
    }
    if (!retained) weather.live_received_us = esp_timer_get_time();
    portENTER_CRITICAL(&panel_state_lock);
    weather_state = weather;
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_mqtt_get_weather(panel_weather_t *out)
{
    portENTER_CRITICAL(&panel_state_lock);
    *out = weather_state;
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_weather_has_now(const panel_weather_t *weather)
{
    return weather->status == PANEL_DEVICE_ONLINE && weather->now.temp != PANEL_WX_NONE;
}

bool panel_mqtt_weather_is_stale(const panel_weather_t *weather, bool online)
{
    if (!online || weather->status != PANEL_DEVICE_ONLINE) return true;
    const int32_t age = panel_age_seconds(weather->observed);
    if (age >= 0) return age > 1800;
    return weather->live_received_us == 0 || esp_timer_get_time() - weather->live_received_us > 1800000000;
}

const char *panel_mqtt_weather_text(panel_wx_condition_t condition)
{
    static const char *const text[] = {
        [PANEL_WX_UNKNOWN] = "Unknown", [PANEL_WX_SUNNY] = "Sunny", [PANEL_WX_CLEAR_NIGHT] = "Clear",
        [PANEL_WX_PARTLY_CLOUDY] = "Partly cloudy", [PANEL_WX_CLOUDY] = "Cloudy", [PANEL_WX_RAIN] = "Rain",
        [PANEL_WX_POURING] = "Heavy rain", [PANEL_WX_SNOW] = "Snow", [PANEL_WX_SLEET] = "Sleet",
        [PANEL_WX_STORM] = "Thunderstorm", [PANEL_WX_FOG] = "Fog", [PANEL_WX_WINDY] = "Windy",
    };
    return condition <= PANEL_WX_WINDY ? text[condition] : text[PANEL_WX_UNKNOWN];
}

static void on_weather(const char *level, size_t length, const cJSON *root, bool retained)
{
    update_weather(root, retained);
}

const panel_route_t panel_weather_routes[] = {
    {"panel/v1/state/weather", 1, false, on_weather},
    {0},
};
