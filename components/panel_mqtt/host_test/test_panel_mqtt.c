/* Host tests for topic routing, payload parsing and command encoding. Run with ./run.sh. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "panel_mqtt_internal.h"
#include "storage_service.h"

/* ---- stand-ins for the connection and the SD card */
static int64_t now_us = 1000000;
static char sent_topic[64], sent_payload[192];
int64_t esp_timer_get_time(void) { return now_us; }
uint32_t esp_random(void) { return 0x0a1b2c3d; }
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos) { return 0; }
bool storage_service_is_ready(void) { return true; }
esp_err_t storage_snapshot_begin(const char *c, const char *i, storage_snapshot_writer_t **w) { return ESP_FAIL; }
esp_err_t storage_snapshot_write(storage_snapshot_writer_t *w, const void *d, size_t s) { return ESP_FAIL; }
esp_err_t storage_snapshot_finish(storage_snapshot_writer_t *w) { return ESP_FAIL; }
void storage_snapshot_abort(storage_snapshot_writer_t *w) {}

bool panel_command_send(const char *topic, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(sent_payload, sizeof(sent_payload), format, arguments);
    va_end(arguments);
    snprintf(sent_topic, sizeof(sent_topic), "%s", topic);
    return true;
}

static int failures;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);                             \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Deliver a message the way panel_mqtt.c does; false when no route takes it. */
static bool deliver(const char *topic, const char *json, bool retained)
{
    const char *level;
    size_t length;
    const panel_route_t *route = panel_route_find(topic, strlen(topic), &level, &length);
    if (!route || (route->live_only && retained)) return false;
    cJSON *root = cJSON_Parse(json);
    CHECK(cJSON_IsObject(root));
    route->handle(level, length, root, retained);
    cJSON_Delete(root);
    return true;
}

static void go_online(void)
{
    panel_state.connected = true;
    panel_gateway_report(true);
}

static void test_routing(void)
{
    CHECK(!deliver("panel/v1/state/unknown", "{}", false));
    CHECK(!deliver("panel/v1/state/devices/nas/history/extra", "{}", false));
    CHECK(!deliver("panel/v1/state/devices/", "{}", false));
    CHECK(!deliver("panel/v1/response/light", "{}", true)); /* responses must be live */
    CHECK(deliver("panel/v1/response/light", "{}", false));
    CHECK(deliver("panel/v1/state/devices/unheard-of", "{\"status\":\"online\"}", false));
}

static void test_gateway_heartbeat(void)
{
    go_online();
    CHECK(panel_mqtt_state().gateway_online);
    panel_gateway_report(false);
    CHECK(panel_mqtt_state().gateway_online); /* grace period */
    now_us += 21000000;
    CHECK(!panel_mqtt_state().gateway_online);
    panel_gateway_report(true);
    now_us += 46000000;
    CHECK(!panel_mqtt_state().gateway_online); /* heartbeat lost */
}

static void test_devices(void)
{
    CHECK(deliver("panel/v1/state/devices/nas",
                  "{\"status\":\"online\",\"level\":\"warn\",\"headline\":\"Volume nearly full\","
                  "\"observed_at\":\"2026-12-18T10:00:00+00:00\","
                  "\"gauges\":[{\"label\":\"CPU\",\"value\":41.5},{\"label\":\"BAT\",\"value\":null,\"kind\":\"level\"}],"
                  "\"facts\":[[\"Uptime\",\"3 days\"],[\"bad\"]]}", true));
    panel_device_t device;
    panel_mqtt_get_device(PANEL_DEVICE_NAS, &device);
    CHECK(device.status == PANEL_DEVICE_ONLINE && device.level == PANEL_LEVEL_WARN);
    CHECK(!strcmp(device.headline, "Volume nearly full"));
    CHECK(device.gauge_count == 2 && device.gauges[0].percent == 41.5f && device.gauges[0].warn == 80);
    CHECK(!device.gauges[1].available && device.gauges[1].invert && device.gauges[1].bad == 15);
    CHECK(device.fact_count == 1 && device.live_received_us == 0 && device.observed == 1797588000);

    CHECK(deliver("panel/v1/state/devices/nas/history",
                  "{\"step\":300,\"series\":[{\"label\":\"CPU\",\"points\":[10,-1,30]}]}", true));
    panel_history_t history;
    panel_mqtt_get_history(PANEL_DEVICE_NAS, &history);
    CHECK(history.step_seconds == 300 && history.series_count == 1 && history.revision == 1);
    CHECK(history.series[0].points[PANEL_HISTORY_POINTS - 3] == 10);
    CHECK(history.series[0].points[PANEL_HISTORY_POINTS - 2] == PANEL_HISTORY_NONE);
    CHECK(history.series[0].points[PANEL_HISTORY_POINTS - 1] == 30);
}

static void test_printer(void)
{
    /* Switched off on purpose: online with level idle, so it is never mistaken for a fault. */
    CHECK(deliver("panel/v1/state/devices/printer",
                  "{\"status\":\"online\",\"level\":\"idle\",\"headline\":\"Switched off\","
                  "\"observed_at\":\"2026-12-26T10:00:00+00:00\",\"gauges\":[],\"facts\":[]}", true));
    panel_device_t printer;
    panel_mqtt_get_device(PANEL_DEVICE_PRINTER, &printer);
    CHECK(printer.status == PANEL_DEVICE_ONLINE && printer.level == PANEL_LEVEL_IDLE);
    CHECK(!strcmp(printer.headline, "Switched off") && printer.gauge_count == 0);

    /* A print job: progress gauges are neutral and carry no thresholds of their own. */
    CHECK(deliver("panel/v1/state/devices/printer",
                  "{\"status\":\"online\",\"headline\":\"Printing 97%\",\"observed_at\":\"2026-12-26T10:00:00+00:00\","
                  "\"gauges\":[{\"label\":\"PRINT\",\"value\":97.0,\"kind\":\"progress\"},"
                  "{\"label\":\"NOZZLE\",\"value\":null,\"kind\":\"progress\"}],"
                  "\"facts\":[[\"File\",\"benchy.gcode\"]]}", true));
    panel_mqtt_get_device(PANEL_DEVICE_PRINTER, &printer);
    CHECK(printer.level == PANEL_LEVEL_OK && printer.gauge_count == 2);
    CHECK(printer.gauges[0].neutral && !printer.gauges[0].invert && printer.gauges[0].percent == 97.0f);
    CHECK(printer.gauges[1].neutral && !printer.gauges[1].available);
}

static void test_home(void)
{
    CHECK(deliver("panel/v1/state/climate/room",
                  "{\"temperature\":{\"status\":\"fresh\",\"unit\":\"\\u00b0C\",\"value\":21.5,"
                  "\"observed_at\":\"2026-12-18T10:00:00+00:00\"}}", false));
    CHECK(panel_mqtt_state().temperature.valid && panel_mqtt_state().temperature.value == 21.5);
    CHECK(!panel_mqtt_state().humidity.valid);

    CHECK(deliver("panel/v1/state/lights",
                  "{\"bedroom\":{\"available\":true,\"on\":true,\"brightness\":60,"
                  "\"observed_at\":\"2026-12-18T10:00:00+00:00\"}}", false));
    CHECK(panel_mqtt_state().lights[0].on && panel_mqtt_state().lights[0].brightness == 60);
    CHECK(panel_mqtt_state().lights[0].hue == -1);

    go_online();
    CHECK(panel_mqtt_send_light(1, 0xabc, true, 50, 120, 80, -1));
    CHECK(!strcmp(sent_topic, "panel/v1/command/light"));
    CHECK(!strcmp(sent_payload, "{\"id\":\"00000abc\",\"light\":\"living_room\",\"on\":true,"
                                "\"brightness\":50,\"hue\":120,\"saturation\":80}"));
    CHECK(panel_mqtt_send_light(0, 0xabd, true, 80, -1, -1, 2700));
    CHECK(!strcmp(sent_payload, "{\"id\":\"00000abd\",\"light\":\"bedroom\",\"on\":true,"
                                "\"brightness\":80,\"kelvin\":2700}"));
    CHECK(deliver("panel/v1/state/lights",
                  "{\"bedroom\":{\"available\":true,\"on\":true,\"brightness\":60,\"mode\":\"white\","
                  "\"kelvin\":2700,\"kmin\":2500,\"kmax\":6500,\"hue\":30,\"saturation\":60,"
                  "\"observed_at\":\"2026-12-18T10:00:00+00:00\"}}", false));
    CHECK(panel_mqtt_state().lights[0].mode == PANEL_LIGHT_MODE_WHITE && panel_mqtt_state().lights[0].kelvin == 2700);
    CHECK(panel_mqtt_state().lights[0].kelvin_min == 2500 && panel_mqtt_state().lights[0].kelvin_max == 6500);
    CHECK(!panel_mqtt_send_light(2, 1, true, -1, -1, -1, -1));
}

static void test_camera(void)
{
    CHECK(deliver("panel/v1/state/camera/front-door",
                  "{\"privacy_available\":true,\"privacy_enabled\":false,\"battery_percent\":84,"
                  "\"ip\":\"999.0.0.1\"}", true));
    go_online();
    CHECK(panel_mqtt_state().camera.battery_percent == 84 && !panel_mqtt_state().camera.ip[0]);
    CHECK(panel_mqtt_state().captures[PANEL_CAM_FRONT_DOOR].availability == PANEL_CAM_ONLINE);
    CHECK(panel_mqtt_request_camera_snapshot(PANEL_CAM_FRONT_DOOR, 5));
    CHECK(!strcmp(sent_payload, "{\"id\":\"00000005\",\"camera\":\"front-door\"}"));
    CHECK(!panel_mqtt_request_camera_snapshot(PANEL_CAM_FRONT_DOOR, 6)); /* one at a time */
    CHECK(deliver("panel/v1/response/camera", "{\"id\":\"00000005\",\"status\":\"busy\"}", false));
    CHECK(panel_mqtt_state().captures[PANEL_CAM_FRONT_DOOR].status == PANEL_CAMERA_FAILED);
    CHECK(!strcmp(panel_mqtt_state().captures[PANEL_CAM_FRONT_DOOR].error, "busy"));

    /* Other cameras only report whether they are online; a request needs that first. */
    CHECK(!panel_mqtt_request_camera_snapshot(PANEL_CAM_PRINTER, 7));
    CHECK(deliver("panel/v1/state/camera/printer", "{\"online\":true,\"observed_at\":\"2026-12-26T10:00:00+00:00\"}", true));
    CHECK(panel_mqtt_state().captures[PANEL_CAM_PRINTER].availability == PANEL_CAM_ONLINE);
    CHECK(panel_mqtt_request_camera_snapshot(PANEL_CAM_PRINTER, 7));
    CHECK(!strcmp(sent_payload, "{\"id\":\"00000007\",\"camera\":\"printer\"}"));
    CHECK(!panel_mqtt_request_camera_snapshot(PANEL_CAM_FRONT_DOOR, 8)); /* the printer's is running */
    /* A response is matched to its camera by request id, so the front door's record is untouched. */
    CHECK(deliver("panel/v1/response/camera", "{\"id\":\"00000007\",\"status\":\"capturing\"}", false));
    CHECK(panel_mqtt_state().captures[PANEL_CAM_PRINTER].status == PANEL_CAMERA_CAPTURING);
    CHECK(panel_mqtt_state().captures[PANEL_CAM_FRONT_DOOR].status == PANEL_CAMERA_FAILED);
    CHECK(deliver("panel/v1/response/camera", "{\"id\":\"00000007\",\"status\":\"camera_unavailable\",\"error\":\"camera_unavailable\"}", false));
    CHECK(!panel_mqtt_capture_busy(&(panel_mqtt_state_t){0}));
    CHECK(deliver("panel/v1/state/camera/printer", "{\"online\":false}", true));
    CHECK(!panel_mqtt_request_camera_snapshot(PANEL_CAM_PRINTER, 9));
    CHECK(deliver("panel/v1/state/camera/unknown-cam", "{\"online\":true}", true)); /* routed, then ignored */
}

static void test_energy(void)
{
    CHECK(deliver("panel/v1/state/energy",
                  "{\"status\":\"online\",\"tariff\":\"Flex\",\"electricity\":{\"rate\":25.35,"
                  "\"standing\":51.45,\"kwh\":[null,4.5],\"cost\":[null,1.65]}}", true));
    panel_energy_t energy;
    panel_mqtt_get_energy(&energy);
    CHECK(energy.status == PANEL_DEVICE_ONLINE && !strcmp(energy.tariff, "Flex"));
    CHECK(energy.electricity.rates_available && energy.electricity.kwh[PANEL_ENERGY_DAYS - 1] == 4.5f);
    CHECK(isnan(energy.electricity.kwh[PANEL_ENERGY_DAYS - 2]) && isnan(energy.gas.kwh[0]));
}

static void test_weather(void)
{
    CHECK(deliver("panel/v1/state/weather",
                  "{\"status\":\"online\",\"now\":{\"c\":\"rainy\",\"t\":11.6,\"feels\":-2.4,\"hum\":87,\"wind\":21},"
                  "\"hours\":{\"h\":23,\"t\":[5.1,null],\"p\":[30],\"c\":\"n?\"},"
                  "\"days\":[{\"d\":\"Sat\",\"hi\":11.6,\"lo\":4.1,\"p\":75,\"c\":\"rainy\"},{\"d\":\"Toolong\"}]}", true));
    panel_weather_t weather;
    panel_mqtt_get_weather(&weather);
    CHECK(weather.status == PANEL_DEVICE_ONLINE && weather.now.condition == PANEL_WX_RAIN);
    CHECK(weather.now.temp == 116 && weather.now.feels == -24 && weather.now.humidity == 87);
    CHECK(weather.now.gust == -1 && weather.now.uv == -1);
    CHECK(weather.hour_count == 2 && weather.hours[0].hour == 23 && weather.hours[0].rain == 30);
    CHECK(weather.hours[0].condition == PANEL_WX_CLEAR_NIGHT && weather.hours[0].temp == 51 && weather.hours[1].hour == 0);
    CHECK(weather.hours[1].condition == PANEL_WX_UNKNOWN && weather.hours[1].temp == PANEL_WX_NONE && weather.hours[1].rain == -1);
    CHECK(weather.day_count == 1 && !strcmp(weather.days[0].name, "Sat") && weather.days[0].low == 41);
    CHECK(!strcmp(panel_mqtt_weather_text(PANEL_WX_STORM), "Thunderstorm"));
    CHECK(deliver("panel/v1/state/weather", "{\"status\":\"offline\"}", true));
    panel_mqtt_get_weather(&weather);
    CHECK(weather.status == PANEL_DEVICE_OFFLINE && weather.hour_count == 0 && weather.now.temp == PANEL_WX_NONE);
}

static void test_todo(void)
{
    CHECK(deliver("panel/v1/state/todo/0",
                  "{\"name\":\"Shopping\",\"items\":[{\"t\":\"Milk\",\"d\":false},{\"t\":\"Eggs\",\"d\":true}]}", true));
    CHECK(deliver("panel/v1/state/todo/9", "{\"name\":\"x\"}", true)); /* routed, then ignored */
    panel_todo_list_t list;
    panel_mqtt_get_todo(0, &list);
    CHECK(list.present && list.count == 2 && list.open == 1 && list.items[1].done);

    go_online();
    CHECK(panel_mqtt_send_todo_toggle(0, "6\" \\ pipe", true));
    CHECK(!strcmp(sent_payload, "{\"id\":\"0a1b2c3d\",\"slot\":0,\"text\":\"6\\\" \\\\ pipe\",\"done\":true}"));
    CHECK(panel_mqtt_send_todo_add(1, "Bread"));
    CHECK(!strcmp(sent_payload, "{\"id\":\"0a1b2c3d\",\"slot\":1,\"add\":\"Bread\"}"));
    CHECK(!panel_mqtt_send_todo_add(0, "line\nbreak"));
}

static void test_alerts(void)
{
    CHECK(deliver("panel/v1/state/alerts",
                  "{\"alerts\":[{\"id\":\"ups-battery\",\"sev\":\"crit\",\"t\":\"UPS on battery, 62%\",\"at\":1800000000},"
                  "{\"id\":\"Bad Id\",\"sev\":\"warn\",\"t\":\"dropped\",\"at\":1},"
                  "{\"id\":\"nas-offline\",\"sev\":\"loud\",\"t\":\"dropped\",\"at\":1},"
                  "{\"id\":\"heating\",\"sev\":\"warn\",\"t\":\"Heating is not responding\"}]}", true));
    panel_alerts_t list;
    panel_mqtt_get_alerts(&list);
    CHECK(list.present && list.count == 2 && list.revision == 1);
    CHECK(!strcmp(list.items[0].id, "ups-battery") && list.items[0].severity == PANEL_ALERT_CRIT);
    CHECK(!strcmp(list.items[0].text, "UPS on battery, 62%") && list.items[0].at == 1800000000);
    CHECK(list.items[1].severity == PANEL_ALERT_WARN && list.items[1].at == 0); /* no time: shown without age */

    CHECK(deliver("panel/v1/state/alerts", "{\"alerts\":[]}", false)); /* all clear */
    panel_mqtt_get_alerts(&list);
    CHECK(list.present && list.count == 0 && list.revision == 2);
    CHECK(deliver("panel/v1/state/alerts", "{\"alerts\":5}", false)); /* malformed: keep the last list */
    panel_mqtt_get_alerts(&list);
    CHECK(list.revision == 2);

    go_online();
    CHECK(panel_mqtt_send_alert_dismiss("ups-battery"));
    CHECK(!strcmp(sent_topic, "panel/v1/command/alerts"));
    CHECK(!strcmp(sent_payload, "{\"id\":\"0a1b2c3d\",\"dismiss\":\"ups-battery\"}"));
    CHECK(panel_mqtt_send_alert_dismiss(NULL));
    CHECK(!strcmp(sent_payload, "{\"id\":\"0a1b2c3d\",\"dismiss\":\"all\"}"));
    CHECK(!panel_mqtt_send_alert_dismiss("x\"y")); /* ids that need escaping are refused */
}

static void test_timestamps_ignore_the_local_zone(void)
{
    /* The user's zone (with daylight saving) must not shift gateway timestamps. */
    setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1);
    tzset();
    const struct {
        struct tm utc;
        time_t expected;
    } cases[] = {
        {{.tm_year = 126, .tm_mon = 6, .tm_mday = 1, .tm_hour = 12}, 1782907200},
        {{.tm_year = 99, .tm_mon = 11, .tm_mday = 31, .tm_hour = 23, .tm_min = 59, .tm_sec = 59}, 946684799},
        {{.tm_year = 128, .tm_mon = 1, .tm_mday = 29, .tm_sec = 1}, 1835395201},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) CHECK(panel_timegm(&cases[i].utc) == cases[i].expected);
    cJSON *root = cJSON_Parse("{\"observed_at\":\"2026-07-01T12:00:00+00:00\"}");
    time_t parsed = 0;
    CHECK(root && panel_json_timestamp(root, &parsed) && parsed == 1782907200);
    cJSON_Delete(root);
    setenv("TZ", "UTC0", 1);
    tzset();
}

int main(void)
{
    setenv("TZ", "UTC0", 1);
    test_timestamps_ignore_the_local_zone();
    test_routing();
    test_gateway_heartbeat();
    test_devices();
    test_printer();
    test_home();
    test_camera();
    test_energy();
    test_weather();
    test_todo();
    test_alerts();
    printf(failures ? "%d check(s) failed\n" : "panel_mqtt host tests passed\n", failures);
    return failures != 0;
}
