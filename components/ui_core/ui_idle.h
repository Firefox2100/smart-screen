#pragma once

/*
 * Idle screen: after settings_store idle_minutes without a touch (0 = never) a black screen covers the UI. By
 * day it shows a dim white clock, the date, a one-line weather summary and the most severe alert; during the
 * night hours (settings_store night_*) the backlight is turned off instead. Any touch dismisses it and is not
 * passed on. Call with the LVGL lock held.
 */

/** Build the (hidden) screen and start watching for inactivity. */
void ui_idle_init(void);
/** Show the idle clock now, whatever the timeout or night setting (Settings uses it as a preview). */
void ui_idle_show(void);
