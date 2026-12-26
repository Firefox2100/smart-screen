#pragma once

/*
 * Weather widgets fed by panel/v1/state/weather: a drawn condition icon, the Home page card,
 * the footer badge and the forecast popup. Call everything with the LVGL lock held.
 */

#include "lvgl.h"
#include "panel_mqtt.h"

/** The latest weather in one shared PSRAM copy (refreshed by each call; UI task only), NULL when out of memory. */
const panel_weather_t *ui_weather_snapshot(void);
/** Whole degrees with a sign only below zero, e.g. "12°"; "--" for PANEL_WX_NONE. */
void ui_weather_format_temp(char *out, size_t size, int16_t tenths);

/** A square icon drawn from LVGL primitives (no image assets). ``background`` fills the moon cut-out. */
lv_obj_t *ui_weather_icon_create(lv_obj_t *parent, int size, lv_color_t background);
void ui_weather_icon_set(lv_obj_t *icon, panel_wx_condition_t condition);

/** Wide card: current conditions plus the next hours. Tapping it opens the forecast popup. */
lv_obj_t *ui_weather_card_create(lv_obj_t *parent, int x, int y, int width, int height);
void ui_weather_card_refresh(const panel_weather_t *weather, bool online);

/** Compact footer badge (icon and temperature) that opens the forecast popup. */
lv_obj_t *ui_weather_badge_create(lv_obj_t *parent, int x, int width, int height);
void ui_weather_badge_refresh(lv_obj_t *badge, const panel_weather_t *weather, bool online);

void ui_weather_open(void);
