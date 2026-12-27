#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"

typedef struct {
    char uri[192];
    char username[64];
    char password[128];
} panel_broker_config_t;

typedef struct {
    bool valid;
    bool stale;
    double value;
    char unit[4];
    time_t observed;
    int64_t live_received_us;
} panel_reading_t;

#define PANEL_LIGHT_COUNT 2
typedef enum {
    PANEL_DEVICE_UNKNOWN,
    PANEL_DEVICE_ONLINE,
    PANEL_DEVICE_STALE,
    PANEL_DEVICE_OFFLINE,
} panel_device_status_t;

/* Monitored devices, one retained topic each: panel/v1/state/devices/<id>.
 * The gateway words every device's summary, so the panel has no per-device parsing. */
typedef enum {
    PANEL_DEVICE_HOME_SERVER,
    PANEL_DEVICE_AI_PC,
    PANEL_DEVICE_NAS,
    PANEL_DEVICE_UPS,
    PANEL_DEVICE_ASA,
    PANEL_DEVICE_PIHOLE,
    PANEL_DEVICE_ROUTER,
    PANEL_DEVICE_PRINTER,
    PANEL_DEVICE_COUNT,
} panel_device_id_t;

/* IDLE: deliberately not in use (a printer that is switched off); shown grey, never a fault. */
typedef enum { PANEL_LEVEL_OK, PANEL_LEVEL_WARN, PANEL_LEVEL_BAD, PANEL_LEVEL_IDLE } panel_level_t;

#define PANEL_GAUGE_MAX 3
#define PANEL_FACT_MAX 8

typedef struct {
    char label[8];
    bool available;
    bool invert;  /* low is bad (a battery), instead of high */
    bool neutral; /* a progress value (a print job): never turns amber or red */
    float percent;
    float warn;   /* percent at which the gauge turns amber / red */
    float bad;
} panel_gauge_t;

typedef struct {
    char label[17];
    char value[41];
} panel_fact_t;

typedef struct {
    panel_device_status_t status;
    panel_level_t level;  /* the gateway's own judgement, e.g. WAN down or UPS on battery */
    char headline[41];    /* optional status line, empty to use the generic one */
    uint8_t gauge_count;
    uint8_t fact_count;
    panel_gauge_t gauges[PANEL_GAUGE_MAX];
    panel_fact_t facts[PANEL_FACT_MAX];
    time_t observed;
    int64_t live_received_us;
} panel_device_t;

/* Recent gauge history from panel/v1/state/devices/<id>/history: whole percents, oldest
 * first, PANEL_HISTORY_NONE where the gateway had no sample. Series match gauges by label. */
#define PANEL_HISTORY_POINTS 48
#define PANEL_HISTORY_NONE 255

typedef struct {
    char label[8];
    uint8_t points[PANEL_HISTORY_POINTS];
} panel_series_t;

typedef struct {
    uint16_t step_seconds;
    uint8_t series_count;
    uint32_t revision; /* changes whenever new history arrives */
    panel_series_t series[PANEL_GAUGE_MAX];
} panel_history_t;

/* Electricity and gas from panel/v1/state/energy: use per calendar day, oldest first, ending today. */
#define PANEL_ENERGY_DAYS 14

typedef struct {
    bool rates_available;
    float rate_pence;     /* per kWh */
    float standing_pence; /* per day */
    float kwh[PANEL_ENERGY_DAYS];  /* NAN where unknown */
    float cost[PANEL_ENERGY_DAYS]; /* pounds, estimated from today's rate; NAN where unknown */
} panel_fuel_t;

typedef struct {
    panel_device_status_t status;
    char tariff[25];
    panel_fuel_t electricity;
    panel_fuel_t gas;
    time_t observed;
    int64_t live_received_us;
} panel_energy_t;

/* Weather from panel/v1/state/weather: current conditions, 24 hourly and up to 7 daily entries.
 * Temperatures are tenths of a degree Celsius, PANEL_WX_NONE where the gateway sent none. */
#define PANEL_WEATHER_HOURS 24
#define PANEL_WEATHER_DAYS 7
#define PANEL_WX_NONE INT16_MIN

typedef enum {
    PANEL_WX_UNKNOWN,
    PANEL_WX_SUNNY,
    PANEL_WX_CLEAR_NIGHT,
    PANEL_WX_PARTLY_CLOUDY,
    PANEL_WX_CLOUDY,
    PANEL_WX_RAIN,
    PANEL_WX_POURING,
    PANEL_WX_SNOW,
    PANEL_WX_SLEET,
    PANEL_WX_STORM,
    PANEL_WX_FOG,
    PANEL_WX_WINDY,
} panel_wx_condition_t;

typedef struct {
    panel_wx_condition_t condition;
    int16_t temp, feels;      /* tenths of a degree, or PANEL_WX_NONE */
    int8_t humidity;          /* percent, -1 unknown */
    int16_t wind, gust;       /* km/h, -1 unknown */
    int8_t uv;                /* -1 unknown */
} panel_wx_now_t;

typedef struct {
    panel_wx_condition_t condition;
    int16_t temp;  /* tenths of a degree, or PANEL_WX_NONE */
    int8_t hour;   /* local hour of day */
    int8_t rain;   /* chance of rain in percent, -1 unknown */
} panel_wx_hour_t;

typedef struct {
    panel_wx_condition_t condition;
    int16_t high, low; /* tenths of a degree, or PANEL_WX_NONE */
    int8_t rain;       /* percent, -1 unknown */
    char name[4];      /* "Sat" */
} panel_wx_day_t;

typedef struct {
    panel_device_status_t status;
    panel_wx_now_t now;
    uint8_t hour_count, day_count;
    panel_wx_hour_t hours[PANEL_WEATHER_HOURS];
    panel_wx_day_t days[PANEL_WEATHER_DAYS];
    time_t observed;
    int64_t live_received_us;
} panel_weather_t;

/* To-do lists from panel/v1/state/todo/<slot>: open items first, then completed. */
#define PANEL_TODO_LISTS 3
#define PANEL_TODO_ITEMS 14

typedef struct {
    char text[33];
    bool done;
} panel_todo_item_t;

typedef struct {
    bool present;
    char name[25];
    uint8_t open;
    uint8_t count;
    panel_todo_item_t items[PANEL_TODO_ITEMS];
    uint32_t revision; /* changes whenever the list arrives */
} panel_todo_list_t;

/* Active alerts from panel/v1/state/alerts, most severe first (the gateway orders them). */
#define PANEL_ALERTS 8

typedef enum {
    PANEL_ALERT_INFO,
    PANEL_ALERT_WARN,
    PANEL_ALERT_CRIT,
} panel_alert_severity_t;

typedef struct {
    char id[25]; /* lowercase letters, digits and '-' */
    panel_alert_severity_t severity;
    char text[41];
    time_t at; /* when the condition became active */
} panel_alert_t;

typedef struct {
    bool present; /* a list has arrived since boot */
    uint8_t count;
    panel_alert_t items[PANEL_ALERTS];
    uint32_t revision; /* changes whenever the list arrives */
} panel_alerts_t;

typedef enum {
    PANEL_CAMERA_IDLE,
    PANEL_CAMERA_QUEUED,
    PANEL_CAMERA_CAPTURING,
    PANEL_CAMERA_RECEIVING,
    PANEL_CAMERA_SAVED,
    PANEL_CAMERA_FAILED,
} panel_camera_status_t;

/* Cameras the gateway can take stills from. A new camera is one entry here, one name in
 * mqtt_camera.c and one gateway CameraSource (see the gateway README, "Adding a camera"). */
typedef enum {
    PANEL_CAM_FRONT_DOOR,
    PANEL_CAM_PRINTER,
    PANEL_CAM_COUNT,
} panel_camera_id_t;

typedef enum {
    PANEL_CAM_AVAILABILITY_UNKNOWN,
    PANEL_CAM_ONLINE,
    PANEL_CAM_OFFLINE,
} panel_camera_availability_t;

/* One camera's latest capture. Only one capture runs at a time across all cameras. */
typedef struct {
    panel_camera_status_t status;
    panel_camera_availability_t availability; /* from panel/v1/state/camera/<id> */
    char request_id[9];
    char capture_id[17];
    char error[24];
} panel_capture_t;

/* Richer state only the Tapo front-door camera reports. */
typedef struct {
    bool privacy_available;
    bool privacy_enabled;
    bool battery_available;
    int battery_percent;
    bool signal_available;
    int rssi_dbm;
    char ip[16];
    uint32_t privacy_request_id;
    uint32_t privacy_response_id;
    bool privacy_response_confirmed;
} panel_camera_t;

typedef enum {
    PANEL_LIGHT_NO_RESULT,
    PANEL_LIGHT_CONFIRMED,
    PANEL_LIGHT_FAILED,
} panel_light_result_t;

typedef enum {
    PANEL_LIGHT_MODE_UNKNOWN,
    PANEL_LIGHT_MODE_WHITE, /* a colour temperature (kelvin); hue and saturation are only derived from it */
    PANEL_LIGHT_MODE_COLOR, /* hue and saturation */
} panel_light_mode_t;

typedef struct {
    panel_reading_t freshness;
    bool on;
    int brightness;
    int hue;
    int saturation;
    panel_light_mode_t mode;
    int kelvin;       /* -1 when unknown */
    int kelvin_min;   /* the light's range, -1 when unknown */
    int kelvin_max;
    uint32_t response_id;
    panel_light_result_t result;
} panel_light_t;

typedef struct {
    panel_reading_t freshness;
    int current;
    int target;
    int min;
    int max;
    char mode[8];
    char action[12];
    uint32_t response_id;
    panel_light_result_t result;
} panel_heating_t;

#define PANEL_TEMP_INVALID (-1000)

typedef struct {
    bool configured;
    bool connected;
    bool gateway_online;
    panel_reading_t temperature;
    panel_reading_t humidity;
    panel_light_t lights[PANEL_LIGHT_COUNT];
    panel_heating_t heating;
    panel_camera_t camera;               /* front door: privacy, battery, signal, address */
    panel_capture_t captures[PANEL_CAM_COUNT];
} panel_mqtt_state_t;

esp_err_t panel_mqtt_init(void);
bool panel_mqtt_configure(const panel_broker_config_t *config);
/** Copy the active broker URI (never credentials: the URI format forbids them) or "" if unset. */
void panel_mqtt_get_broker_uri(char *out, size_t size);
panel_mqtt_state_t panel_mqtt_state(void);
bool panel_mqtt_reading_is_stale(panel_reading_t reading, bool online);
/** Copy one device's summary (a few hundred bytes, so it is not part of panel_mqtt_state()). */
void panel_mqtt_get_device(panel_device_id_t id, panel_device_t *out);
void panel_mqtt_get_history(panel_device_id_t id, panel_history_t *out);
void panel_mqtt_get_energy(panel_energy_t *out);
void panel_mqtt_get_weather(panel_weather_t *out);
/** True when the gateway reports weather with a current temperature. */
bool panel_mqtt_weather_has_now(const panel_weather_t *weather);
/** True when the weather is missing, offline, or older than 30 minutes. */
bool panel_mqtt_weather_is_stale(const panel_weather_t *weather, bool online);
/** Display text for a condition ("Light rain" style, at most 15 characters). */
const char *panel_mqtt_weather_text(panel_wx_condition_t condition);
/** True when the energy summary is missing, offline, or older than 15 minutes. */
bool panel_mqtt_energy_is_stale(const panel_energy_t *energy, bool online);
/** Seconds since the energy summary was published, or -1 when unknown. */
int32_t panel_mqtt_energy_age_seconds(const panel_energy_t *energy);
void panel_mqtt_get_todo(unsigned slot, panel_todo_list_t *out);
/** Complete or reopen the item with this text; the gateway confirms by republishing the list. */
bool panel_mqtt_send_todo_toggle(unsigned slot, const char *text, bool done);
bool panel_mqtt_send_todo_add(unsigned slot, const char *text);
void panel_mqtt_get_alerts(panel_alerts_t *out);
/** Ask the gateway to hide one alert (its id), or every alert when id is NULL. */
bool panel_mqtt_send_alert_dismiss(const char *id);
/** True when the device is not currently reporting fresh data (or the broker link is down). */
bool panel_mqtt_device_is_stale(const panel_device_t *device, bool online);
/** Seconds since the device's sample was taken, or -1 when unknown (clock unsynchronized). */
int32_t panel_mqtt_device_age_seconds(const panel_device_t *device);
/** Set any of brightness (1-100), a colour (hue 0-360 with saturation 0-100) or a white (kelvin); pass -1 to leave one alone. */
bool panel_mqtt_send_light(unsigned index, uint32_t id, bool on, int brightness,
                          int hue, int saturation, int kelvin);
bool panel_mqtt_send_heating(uint32_t id, int target);
/** The camera's id on the wire ("front-door", "printer"), or NULL when out of range. */
const char *panel_mqtt_camera_name(panel_camera_id_t camera);
/** True while any camera's capture is queued, running or arriving. */
bool panel_mqtt_capture_busy(const panel_mqtt_state_t *state);
/** Ask the gateway for one still. False when it cannot be tried (offline, busy, privacy, no SD). */
bool panel_mqtt_request_camera_snapshot(panel_camera_id_t camera, uint32_t id);
bool panel_mqtt_set_camera_privacy(uint32_t id, bool enabled);
