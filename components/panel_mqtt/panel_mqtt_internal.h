#pragma once

/*
 * Shared between the panel_mqtt source files; not part of the component's API.
 *
 * panel_mqtt.c owns the connection, the outgoing command queue and provisioning.
 * mqtt_common.c owns the shared state and JSON helpers. Each mqtt_<feature>.c parses
 * its own topics, lists them in a route table and provides the matching public functions.
 */
#include <stdarg.h>

#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "mqtt_client.h"
#include "panel_mqtt.h"

#define WALL_CLOCK_SET 1704067200 /* the unset ESP32 wall clock starts in 1970 */

extern portMUX_TYPE panel_state_lock;
extern panel_mqtt_state_t panel_state; /* guarded by panel_state_lock */

/* Gateway liveness, fed by the availability topic. */
void panel_gateway_report(bool online);
void panel_gateway_reset(void);

/* JSON helpers: each rejects a missing, mistyped or out-of-range value. */
int panel_json_int(const cJSON *object, const char *key, int min, int max); /* -1 if rejected */
bool panel_json_number(const cJSON *object, const char *key, double min, double max, double *out);
bool panel_json_string(const cJSON *item, char *out, size_t size);
/** Parse root.observed_at, "YYYY-MM-DDTHH:MM:SS+00:00". */
bool panel_json_timestamp(const cJSON *root, time_t *out);
/** UTC broken-down time to time_t, whatever the local time zone (mktime would apply it). */
time_t panel_timegm(const struct tm *utc);
bool panel_valid_request_id(const char *value); /* eight lowercase hex digits */
/** Seconds since a sample time, or -1 when it or the wall clock is unknown. */
int32_t panel_age_seconds(time_t observed);

/** Queue one command for publication; false when the queue is full. */
bool panel_command_send(const char *topic, const char *format, ...) __attribute__((format(printf, 2, 3)));

/* One subscription. The filter may contain a single '+' level, whose text the handler gets. */
typedef struct {
    const char *filter;
    int qos;
    bool live_only; /* drop retained deliveries (command responses) */
    void (*handle)(const char *level, size_t level_length, const cJSON *root, bool retained);
} panel_route_t;

/* Route tables, each ending with a NULL filter. */
extern const panel_route_t panel_home_routes[];
extern const panel_route_t panel_camera_routes[];
extern const panel_route_t panel_device_routes[];
extern const panel_route_t panel_energy_routes[];
extern const panel_route_t panel_weather_routes[];
extern const panel_route_t panel_todo_routes[];
extern const panel_route_t panel_alert_routes[];

/** The route matching a topic, or NULL. */
const panel_route_t *panel_route_find(const char *topic, size_t length, const char **level,
                                      size_t *level_length);
void panel_route_subscribe(esp_mqtt_client_handle_t client);

/* Camera stills arrive as chunked binary messages, outside the JSON routes. */
#define PANEL_CAMERA_IMAGE_PREFIX "panel/v1/state/camera/snapshot/"
/** True when the event belonged to a still image and has been consumed. */
bool panel_camera_receive_image(esp_mqtt_event_handle_t event);
void panel_camera_disconnected(void);
