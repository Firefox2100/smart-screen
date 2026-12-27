#pragma once

/*
 * Light colour: the colour a light is showing, and the dialog for changing it. White lights are set by
 * a warm-to-cool slider (colour temperature) and coloured ones by a rainbow strip plus a soft-to-vivid
 * strip and common-colour dots, so nobody has to know what a hue number means. Every control paints the
 * colour it would produce, and a preview circle names and shows the result. Call with the LVGL lock held.
 */

#include <stdbool.h>

#include "lvgl.h"
#include "panel_mqtt.h"

/** The colour to show for a light's reported state (a warm white when it reports none). */
lv_color_t ui_light_color(const panel_light_t *light);

/** Send the chosen settings. Exactly one of (hue, saturation) or kelvin is >= 0. True when it was sent. */
typedef bool (*ui_light_apply_cb)(unsigned index, int brightness, int hue, int saturation, int kelvin);

void ui_light_dialog_open(lv_obj_t *parent, unsigned index, const char *name, const panel_light_t *light,
                          ui_light_apply_cb apply);
bool ui_light_dialog_is_open(void);
/** Enable or disable Apply (the light can become unavailable while the dialog is open). */
void ui_light_dialog_set_ready(bool ready);
