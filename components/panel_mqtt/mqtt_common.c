#include "panel_mqtt_internal.h"

#include <math.h>
#include <string.h>

#include "esp_timer.h"

portMUX_TYPE panel_state_lock = portMUX_INITIALIZER_UNLOCKED;
panel_mqtt_state_t panel_state;

/* The gateway sends "online" every 15 s and "offline" whenever its Home Assistant link
 * drops (it normally reconnects within seconds). The panel treats it as offline only after
 * no heartbeat for 3 intervals, or an "offline" that has outlasted a short grace period. */
#define GATEWAY_HEARTBEAT_TIMEOUT_US (45LL * 1000000)
#define GATEWAY_OFFLINE_GRACE_US (20LL * 1000000)
static int64_t gateway_heard_us;   /* last "online" message, 0 = none this session */
static int64_t gateway_offline_us; /* first "offline" since that message, 0 = none */

void panel_gateway_report(bool online)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&panel_state_lock);
    if (online) {
        gateway_heard_us = now;
        gateway_offline_us = 0;
    } else if (!gateway_offline_us) {
        gateway_offline_us = now;
    }
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_gateway_reset(void)
{
    portENTER_CRITICAL(&panel_state_lock);
    gateway_heard_us = gateway_offline_us = 0;
    portEXIT_CRITICAL(&panel_state_lock);
}

panel_mqtt_state_t panel_mqtt_state(void)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&panel_state_lock);
    panel_mqtt_state_t snapshot = panel_state;
    snapshot.gateway_online = snapshot.connected && gateway_heard_us &&
                              now - gateway_heard_us < GATEWAY_HEARTBEAT_TIMEOUT_US &&
                              (!gateway_offline_us || now - gateway_offline_us < GATEWAY_OFFLINE_GRACE_US);
    portEXIT_CRITICAL(&panel_state_lock);
    return snapshot;
}

bool panel_mqtt_reading_is_stale(panel_reading_t reading, bool online)
{
    if (!online || reading.stale) {
        return true;
    }
    time_t now = time(NULL);
    if (now >= 1704067200) { /* The unset ESP32 wall clock starts in 1970. */
        double age = difftime(now, reading.observed);
        return age < -5 || age > 60;
    }
    /* Before SNTP, only live MQTT deliveries can establish freshness. */
    return reading.live_received_us == 0 ||
           esp_timer_get_time() - reading.live_received_us > 60000000;
}

int panel_json_int(const cJSON *object, const char *key, int min, int max)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < min || value->valuedouble > max) {
        return -1;
    }
    return value->valueint;
}

bool panel_json_number(const cJSON *object, const char *key, double min, double max,
                        double *out)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble) ||
        value->valuedouble < min || value->valuedouble > max) {
        return false;
    }
    *out = value->valuedouble;
    return true;
}

bool panel_json_string(const cJSON *item, char *out, size_t size)
{
    const char *text = cJSON_GetStringValue(item);
    if (!text || strlen(text) >= size) return false;
    strlcpy(out, text, size);
    return true;
}

bool panel_json_timestamp(const cJSON *root, time_t *out)
{
    const char *stamp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "observed_at"));
    if (!stamp) {
        return false;
    }
    struct tm timestamp = {0};
    const char *tail = strptime(stamp, "%Y-%m-%dT%H:%M:%S", &timestamp);
    if (!tail || strcmp(tail, "+00:00")) {
        return false;
    }
    *out = panel_timegm(&timestamp);
    return true;
}

time_t panel_timegm(const struct tm *utc)
{
    /* Days from the civil date (proleptic Gregorian), then add the time of day. */
    long year = utc->tm_year + 1900L;
    const long month = utc->tm_mon + 1;
    year -= month <= 2;
    const long era = (year >= 0 ? year : year - 399) / 400;
    const long yoe = year - era * 400;
    const long doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + utc->tm_mday - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400L + utc->tm_hour * 3600L + utc->tm_min * 60L + utc->tm_sec);
}

bool panel_valid_request_id(const char *value)
{
    return value && strlen(value) == 8 && strspn(value, "0123456789abcdef") == 8;
}

int32_t panel_age_seconds(time_t observed)
{
    time_t now = time(NULL);
    if (now < WALL_CLOCK_SET || !observed) return -1;
    double age = difftime(now, observed);
    return age < 0 ? 0 : (int32_t)age;
}
