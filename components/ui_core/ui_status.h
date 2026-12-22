#pragma once

/*
 * Plain-text status summaries shared by the footer and the settings page.
 * Every state, including unconfigured, offline and stale, has explicit text.
 */

#include "lvgl.h"
#include "panel_mqtt.h"
#include "wifi_service.h"

typedef enum {
    UI_LEVEL_IDLE,
    UI_LEVEL_OK,
    UI_LEVEL_WARN,
    UI_LEVEL_BAD,
} ui_level_t;

lv_color_t ui_level_color(ui_level_t level);

/** Wi-Fi summary: the SSID or IP when connected, otherwise the failure or idle state. */
const char *ui_status_wifi(const wifi_service_snapshot_t *snapshot, ui_level_t *level);

/** Broker and gateway summary. */
const char *ui_status_server(const panel_mqtt_state_t *state, ui_level_t *level);
