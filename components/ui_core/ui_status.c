#include "ui_status.h"

#include "ui_theme.h"

lv_color_t ui_level_color(ui_level_t level)
{
    switch (level) {
    case UI_LEVEL_OK:
        return UI_COLOR_OK;
    case UI_LEVEL_WARN:
        return UI_COLOR_WARN;
    case UI_LEVEL_BAD:
        return UI_COLOR_BAD;
    default:
        return UI_COLOR_MUTED;
    }
}

const char *ui_status_wifi(const wifi_service_snapshot_t *snapshot, ui_level_t *level)
{
    switch (snapshot->state) {
    case WIFI_SERVICE_CONNECTED:
        *level = UI_LEVEL_OK;
        return snapshot->connected_ssid[0] ? snapshot->connected_ssid : "Connected";
    case WIFI_SERVICE_CONNECTING:
        *level = UI_LEVEL_WARN;
        return "Connecting...";
    case WIFI_SERVICE_SCANNING:
        *level = UI_LEVEL_WARN;
        return "Scanning...";
    case WIFI_SERVICE_ERROR:
        *level = UI_LEVEL_BAD;
        return "Connection failed";
    case WIFI_SERVICE_DISCONNECTED:
        *level = UI_LEVEL_BAD;
        return "Disconnected";
    default:
        *level = UI_LEVEL_IDLE;
        return "Wi-Fi not configured";
    }
}

const char *ui_status_server(const panel_mqtt_state_t *state, ui_level_t *level)
{
    if (!state->configured) {
        *level = UI_LEVEL_IDLE;
        return "Server not configured";
    }
    if (!state->connected) {
        *level = UI_LEVEL_BAD;
        return "Broker offline";
    }
    if (!state->gateway_online) {
        *level = UI_LEVEL_WARN;
        return "Gateway offline";
    }
    *level = UI_LEVEL_OK;
    return "Server online";
}
