/* Topic table: which module handles which topic. */
#include "panel_mqtt_internal.h"

#include <string.h>

static const panel_route_t *const tables[] = {
    panel_home_routes, panel_camera_routes, panel_device_routes, panel_energy_routes, panel_weather_routes,
    panel_todo_routes, panel_alert_routes,
};

static bool matches(const char *filter, const char *topic, size_t length, const char **level,
                    size_t *level_length)
{
    const char *plus = strchr(filter, '+');
    if (!plus) return length == strlen(filter) && !memcmp(topic, filter, length);
    const size_t head = (size_t)(plus - filter);
    const size_t tail = strlen(plus + 1);
    if (length <= head + tail || memcmp(topic, filter, head) ||
        memcmp(topic + length - tail, plus + 1, tail)) {
        return false;
    }
    *level = topic + head;
    *level_length = length - head - tail;
    return !memchr(*level, '/', *level_length); /* '+' is exactly one level */
}

const panel_route_t *panel_route_find(const char *topic, size_t length, const char **level,
                                      size_t *level_length)
{
    if (!topic) return NULL;
    for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); ++t) {
        for (const panel_route_t *route = tables[t]; route->filter; ++route) {
            *level = NULL;
            *level_length = 0;
            if (matches(route->filter, topic, length, level, level_length)) return route;
        }
    }
    return NULL;
}

void panel_route_subscribe(esp_mqtt_client_handle_t client)
{
    for (size_t t = 0; t < sizeof(tables) / sizeof(tables[0]); ++t) {
        for (const panel_route_t *route = tables[t]; route->filter; ++route) {
            esp_mqtt_client_subscribe(client, route->filter, route->qos);
        }
    }
}
