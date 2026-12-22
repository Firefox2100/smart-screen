#include "ui_pages.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board_waveshare_7b.h"
#include "esp_random.h"
#include "panel_mqtt.h"
#include "ui_nav.h"
#include "ui_status.h"
#include "ui_template.h"
#include "ui_theme.h"

/*
 * Home dashboard. Three columns over the template's content area:
 *   climate  - temperature arc gauge and humidity bar (bedroom for now)
 *   heating  - target arc with a concentric current-temperature arc
 *   lights   - one tile per light with a color swatch and brightness bar
 * Reported state is rendered once a second from panel_mqtt_state(); user intents
 * (light toggle/adjust, heating target) go through the existing request paths.
 */

#define CARD_TOP 12
#define CARD_HEIGHT (UI_CONTENT_HEIGHT - 2 * CARD_TOP)
/* The lights column runs to the right margin and is notched around the Cameras side tab;
 * its content keeps UI_SIDE_TAB_CONTENT_INSET from the right edge. */
#define CLIMATE_X 20
#define CLIMATE_W 290
#define HEATING_X 324
#define HEATING_W 330
#define LIGHTS_X 668
#define LIGHTS_W (UI_CONTENT_WIDTH - UI_PAGE_MARGIN - LIGHTS_X)
#define LIGHTS_PAD_R UI_SIDE_TAB_CONTENT_INSET
#define LIGHT_GAP 16
#define LIGHT_H ((CARD_HEIGHT - LIGHT_GAP) / 2)

#define TEMP_GAUGE_MIN 0
#define TEMP_GAUGE_MAX 400 /* tenths of a degree */

static lv_obj_t *home_screen;
static lv_obj_t *climate_chip;
static lv_obj_t *temp_arc;
static lv_obj_t *temp_value;
static lv_obj_t *temp_unit;
static lv_obj_t *humidity_value;
static lv_obj_t *humidity_bar;
static lv_obj_t *light_states[PANEL_LIGHT_COUNT];
static lv_obj_t *light_swatches[PANEL_LIGHT_COUNT];
static lv_obj_t *light_bars[PANEL_LIGHT_COUNT];
static lv_obj_t *light_levels[PANEL_LIGHT_COUNT];
static lv_obj_t *light_tiles[PANEL_LIGHT_COUNT];
static const char *const light_names[PANEL_LIGHT_COUNT] = {"Bedroom", "Living room"};
static uint32_t light_requests[PANEL_LIGHT_COUNT];
static uint32_t light_deadlines[PANEL_LIGHT_COUNT];
static bool light_failed[PANEL_LIGHT_COUNT];
static lv_obj_t *light_popup;
static lv_obj_t *light_brightness;
static lv_obj_t *light_hue;
static lv_obj_t *light_saturation;
static lv_obj_t *light_color_enabled;
static lv_obj_t *light_preview;
static lv_obj_t *light_apply;
static unsigned editing_light;
static lv_obj_t *heating_chip;
static lv_obj_t *heating_mode;
static lv_obj_t *heating_target_arc;
static lv_obj_t *heating_current_arc;
static lv_obj_t *heating_target_value;
static lv_obj_t *heating_current_value;
static lv_obj_t *heating_min_label;
static lv_obj_t *heating_max_label;
static lv_obj_t *heating_adjust;
static lv_obj_t *heating_popup;
static lv_obj_t *heating_draft_label;
static lv_obj_t *heating_apply;
static int heating_draft;
static uint32_t heating_request;
static uint32_t heating_sent_at;
static bool heating_failed;


static bool light_ready(panel_mqtt_state_t state, unsigned i)
{
    return state.lights[i].freshness.valid &&
           !panel_mqtt_reading_is_stale(state.lights[i].freshness,
                                       state.connected && state.gateway_online);
}

static bool send_light(unsigned i, bool on, int brightness, int hue, int saturation)
{
    if (light_requests[i] || !light_ready(panel_mqtt_state(), i)) {
        return false;
    }
    uint32_t id = esp_random();
    if (!id) {
        id = 1;
    }
    if (!panel_mqtt_send_light(i, id, on, brightness, hue, saturation)) {
        light_failed[i] = true;
        return false;
    }
    light_requests[i] = id;
    light_deadlines[i] = lv_tick_get();
    light_failed[i] = false;
    return true;
}

static void toggle_light(lv_event_t *event)
{
    unsigned i = (uintptr_t)lv_event_get_user_data(event);
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    send_light(i, !snapshot.lights[i].on, -1, -1, -1);
}

static void close_light_popup(lv_event_t *event)
{
    lv_obj_delete(light_popup);
    light_popup = NULL;
}

static void apply_light(lv_event_t *event)
{
    bool color = lv_obj_has_state(light_color_enabled, LV_STATE_CHECKED);
    if (send_light(editing_light, true, lv_slider_get_value(light_brightness),
                   color ? lv_slider_get_value(light_hue) : -1,
                   color ? lv_slider_get_value(light_saturation) : -1)) {
        close_light_popup(NULL);
    }
}

static void preview_light(lv_event_t *event)
{
    if (event && lv_event_get_target_obj(event) != light_brightness) {
        lv_obj_add_state(light_color_enabled, LV_STATE_CHECKED);
    }
    int hue = lv_slider_get_value(light_hue);
    int saturation = lv_slider_get_value(light_saturation);
    int brightness = lv_slider_get_value(light_brightness);
    lv_label_set_text_fmt(light_preview, "%d%% brightness    %d° hue    %d%% saturation",
                          brightness, hue, saturation);
    lv_obj_set_style_bg_color(light_hue, lv_color_hsv_to_rgb(hue, saturation, 100),
                              LV_PART_INDICATOR);
}

static lv_obj_t *light_slider(lv_obj_t *parent, const char *name, int y,
                              int min, int max, int value)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, name);
    lv_obj_set_pos(label, 24, y - 7);
    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_size(slider, 410, 18);
    lv_obj_set_pos(slider, 170, y);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_pad_all(slider, 10, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, preview_light, LV_EVENT_VALUE_CHANGED, NULL);
    return slider;
}

static void open_light_popup(lv_event_t *event)
{
    unsigned i = (uintptr_t)lv_event_get_user_data(event);
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    if (light_popup || light_requests[i] || !light_ready(snapshot, i)) {
        return;
    }
    editing_light = i;
    panel_light_t light = snapshot.lights[i];
    light_popup = lv_obj_create(home_screen);
    lv_obj_set_size(light_popup, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_style_bg_color(light_popup, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(light_popup, LV_OPA_70, 0);
    lv_obj_set_style_border_width(light_popup, 0, 0);
    lv_obj_set_scrollable(light_popup, false);
    lv_obj_t *dialog = lv_obj_create(light_popup);
    lv_obj_set_size(dialog, 640, 392);
    lv_obj_center(dialog);
    lv_obj_set_style_pad_all(dialog, 0, 0);
    lv_obj_set_style_bg_color(dialog, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_border_width(dialog, 0, 0);
    lv_obj_set_style_radius(dialog, 16, 0);
    lv_obj_set_scrollable(dialog, false);
    lv_obj_t *title = lv_label_create(dialog);
    lv_label_set_text_fmt(title, "%s light", light_names[i]);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, UI_COLOR_TEXT, 0);
    lv_obj_set_pos(title, 24, 20);
    light_brightness = light_slider(dialog, "Brightness", 93, 1, 100,
                                   light.brightness > 0 ? light.brightness : 100);
    light_hue = light_slider(dialog, "Hue", 155, 0, 359, light.hue >= 0 ? light.hue % 360 : 0);
    light_saturation = light_slider(dialog, "Saturation", 217, 0, 100,
                                  light.saturation >= 0 ? light.saturation : 100);
    light_color_enabled = lv_checkbox_create(dialog);
    lv_checkbox_set_text(light_color_enabled, "Apply color");
    lv_obj_set_style_text_color(light_color_enabled, UI_COLOR_TEXT, 0);
    lv_obj_set_pos(light_color_enabled, 24, 262);
    light_preview = lv_label_create(dialog);
    lv_obj_set_style_text_font(light_preview, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(light_preview, UI_COLOR_MUTED, 0);
    lv_obj_set_pos(light_preview, 180, 268);
    preview_light(NULL);
    light_apply = ui_button_create(dialog, light.on ? "Apply" : "Turn on and apply", 215, 52);
    lv_obj_set_pos(light_apply, 399, 320);
    lv_obj_add_event_cb(light_apply, apply_light, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel = ui_button_create(dialog, "Cancel", 130, 52);
    lv_obj_set_pos(cancel, 250, 320);
    lv_obj_add_event_cb(cancel, close_light_popup, LV_EVENT_CLICKED, NULL);
}


static bool heating_can_adjust(panel_mqtt_state_t state)
{
    panel_heating_t heating = state.heating;
    return !heating_request && heating.freshness.valid &&
           !panel_mqtt_reading_is_stale(heating.freshness, state.connected && state.gateway_online) &&
           heating.target != PANEL_TEMP_INVALID && heating.min != PANEL_TEMP_INVALID &&
           heating.max != PANEL_TEMP_INVALID &&
           (!strcmp(heating.mode, "heat") || !strcmp(heating.mode, "auto"));
}

static void close_heating(lv_event_t *event)
{
    lv_obj_delete(heating_popup);
    heating_popup = NULL;
}

static void change_heating_draft(lv_event_t *event)
{
    if (!heating_can_adjust(panel_mqtt_state())) {
        return;
    }
    panel_heating_t reported = panel_mqtt_state().heating;
    int candidate = heating_draft + (lv_event_get_user_data(event) ? 5 : -5);
    if (candidate >= reported.min && candidate <= reported.max) {
        heating_draft = candidate;
        lv_label_set_text_fmt(heating_draft_label, "%.1f °C", heating_draft / 10.0);
    }
}

static void apply_heating(lv_event_t *event)
{
    panel_mqtt_state_t state = panel_mqtt_state();
    if (!heating_can_adjust(state)) {
        return;
    }
    if (heating_draft == state.heating.target) {
        close_heating(NULL);
        return;
    }
    uint32_t id = esp_random();
    if (!id) {
        id = 1;
    }
    if (panel_mqtt_send_heating(id, heating_draft)) {
        heating_request = id;
        heating_sent_at = lv_tick_get();
        heating_failed = false;
    } else {
        heating_failed = true;
    }
    close_heating(NULL);
}

static void open_heating(lv_event_t *event)
{
    panel_mqtt_state_t state = panel_mqtt_state();
    if (heating_popup || !heating_can_adjust(state)) {
        return;
    }
    heating_draft = ((state.heating.target + 2) / 5) * 5;
    heating_popup = lv_obj_create(home_screen);
    lv_obj_set_size(heating_popup, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_style_bg_color(heating_popup, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(heating_popup, LV_OPA_70, 0);
    lv_obj_set_style_border_width(heating_popup, 0, 0);
    lv_obj_set_scrollable(heating_popup, false);
    lv_obj_t *dialog = lv_obj_create(heating_popup);
    lv_obj_set_size(dialog, 510, 278);
    lv_obj_center(dialog);
    lv_obj_set_style_pad_all(dialog, 0, 0);
    lv_obj_set_style_bg_color(dialog, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_border_width(dialog, 0, 0);
    lv_obj_set_style_radius(dialog, 16, 0);
    lv_obj_set_scrollable(dialog, false);
    lv_obj_t *title = lv_label_create(dialog);
    lv_label_set_text(title, "Heating target");
    lv_obj_set_style_text_color(title, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_pos(title, 26, 24);
    lv_obj_t *less = ui_button_create(dialog, "-", 70, 60);
    lv_obj_set_pos(less, 70, 103);
    lv_obj_add_event_cb(less, change_heating_draft, LV_EVENT_CLICKED, NULL);
    lv_obj_t *more = ui_button_create(dialog, "+", 70, 60);
    lv_obj_set_pos(more, 370, 103);
    lv_obj_add_event_cb(more, change_heating_draft, LV_EVENT_CLICKED, (void *)1);
    heating_draft_label = lv_label_create(dialog);
    lv_obj_set_style_text_color(heating_draft_label, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_font(heating_draft_label, &lv_font_montserrat_32, 0);
    lv_label_set_text_fmt(heating_draft_label, "%.1f °C", heating_draft / 10.0);
    lv_obj_align(heating_draft_label, LV_ALIGN_TOP_MID, 0, 112);
    lv_obj_t *cancel = ui_button_create(dialog, "Cancel", 130, 52);
    lv_obj_set_pos(cancel, 184, 201);
    lv_obj_add_event_cb(cancel, close_heating, LV_EVENT_CLICKED, NULL);
    heating_apply = ui_button_create(dialog, "Apply target", 155, 52);
    lv_obj_set_pos(heating_apply, 329, 201);
    lv_obj_add_event_cb(heating_apply, apply_heating, LV_EVENT_CLICKED, NULL);
}


/* ---- view helpers ---------------------------------------------------- */

static lv_obj_t *add_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, text);
    return label;
}

/* Centered label with a fixed width so its text can change without re-layout surprises. */
static lv_obj_t *add_centered(lv_obj_t *parent, const lv_font_t *font, lv_color_t color,
                              const char *text, int width, int x_offset, int y)
{
    lv_obj_t *label = add_label(parent, font, color, text);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, x_offset, y);
    return label;
}

/* Pill-shaped status tag in the top-right corner of a card. */
static lv_obj_t *add_chip(lv_obj_t *card)
{
    lv_obj_t *chip = add_label(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_set_style_radius(chip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_20, 0);
    lv_obj_set_style_pad_hor(chip, 12, 0);
    lv_obj_set_style_pad_ver(chip, 4, 0);
    lv_obj_align(chip, LV_ALIGN_TOP_RIGHT, -16, 16);
    return chip;
}

static void set_chip(lv_obj_t *chip, const char *text, lv_color_t color)
{
    lv_label_set_text(chip, text);
    lv_obj_set_style_text_color(chip, color, 0);
    lv_obj_set_style_bg_color(chip, color, 0);
}

/* 270-degree read-only gauge, open at the bottom. */
static lv_obj_t *create_gauge(lv_obj_t *card, int size, int width, int y, int min, int max)
{
    lv_obj_t *arc = lv_arc_create(card);
    lv_obj_set_size(arc, size, size);
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, y + (250 - size) / 2);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, min, max);
    lv_arc_set_value(arc, min);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(arc, false);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(arc, 0, 0);
    lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, UI_COLOR_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    return arc;
}

static lv_obj_t *create_bar(lv_obj_t *parent, int width, int height)
{
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_set_size(bar, width, height);
    lv_bar_set_range(bar, 0, 100);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, UI_COLOR_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    return bar;
}

static int clamp_int(int value, int min, int max)
{
    return value < min ? min : value > max ? max : value;
}

static lv_color_t temperature_color(double celsius)
{
    return celsius < 18.0 ? UI_COLOR_ACCENT : celsius <= 25.0 ? UI_COLOR_OK : UI_COLOR_HEAT;
}

/* ---- lights ---------------------------------------------------------- */

static void refresh_lights(panel_mqtt_state_t state)
{
    for (unsigned i = 0; i < PANEL_LIGHT_COUNT; ++i) {
        panel_light_t light = state.lights[i];
        if (light_requests[i] && light.response_id == light_requests[i]) {
            light_requests[i] = 0;
            light_failed[i] = light.result != PANEL_LIGHT_CONFIRMED;
        } else if (light_requests[i] &&
                   (!state.connected || !state.gateway_online || lv_tick_elaps(light_deadlines[i]) > 105000)) {
            light_requests[i] = 0;
            light_failed[i] = true;
        }
        bool ready = light_ready(state, i);
        bool lit = ready && light.on;
        const char *status = light_requests[i] ? "Waiting for Home Assistant..." :
                             !ready ? "Unavailable" :
                             light_failed[i] ? (light.on ? "On - change unconfirmed" : "Off - change unconfirmed") :
                             light.on ? "On" : "Off";
        lv_label_set_text(light_states[i], status);
        lv_obj_set_style_text_color(light_states[i],
                                    light_failed[i] ? UI_COLOR_WARN : lit ? UI_COLOR_TEXT : UI_COLOR_MUTED, 0);

        lv_color_t color = lit ? (light.hue >= 0 && light.saturation >= 0
                                      ? lv_color_hsv_to_rgb(light.hue % 360, light.saturation, 100)
                                      : lv_color_hex(0xffd68c))
                               : UI_COLOR_SURFACE_ALT;
        lv_obj_set_style_bg_color(light_swatches[i], color, 0);
        lv_obj_set_style_shadow_color(light_swatches[i], color, 0);
        lv_obj_set_style_shadow_opa(light_swatches[i], lit ? LV_OPA_60 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(light_tiles[i], lit ? color : UI_COLOR_BORDER, 0);

        int level = lit && light.brightness >= 0 ? clamp_int(light.brightness, 0, 100) : 0;
        lv_bar_set_value(light_bars[i], level, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(light_bars[i], color, LV_PART_INDICATOR);
        if (lit && light.brightness >= 0) {
            lv_label_set_text_fmt(light_levels[i], "%d%%", level);
        } else {
            lv_label_set_text(light_levels[i], lit ? "On" : "--");
        }
    }
    if (light_popup) {
        if (light_ready(state, editing_light)) {
            lv_obj_remove_state(light_apply, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(light_apply, LV_STATE_DISABLED);
        }
    }
}

/* ---- heating --------------------------------------------------------- */

static void refresh_heating(panel_mqtt_state_t state)
{
    panel_heating_t h = state.heating;
    bool online = state.connected && state.gateway_online;
    if (heating_request && h.response_id == heating_request) {
        heating_request = 0;
        heating_failed = h.result != PANEL_LIGHT_CONFIRMED;
    } else if (heating_request && (!online || lv_tick_elaps(heating_sent_at) > 95000)) {
        heating_request = 0;
        heating_failed = true;
    }
    bool known = h.freshness.valid;
    bool stale = known && panel_mqtt_reading_is_stale(h.freshness, online);
    bool has_range = known && h.min != PANEL_TEMP_INVALID && h.max != PANEL_TEMP_INVALID && h.min < h.max;
    bool heat_active = !strcmp(h.mode, "heat") || !strcmp(h.mode, "auto");

    if (has_range) {
        lv_arc_set_range(heating_target_arc, h.min, h.max);
        lv_arc_set_range(heating_current_arc, h.min, h.max);
        lv_label_set_text_fmt(heating_min_label, "%d°", h.min / 10);
        lv_label_set_text_fmt(heating_max_label, "%d°", h.max / 10);
    }
    int target = has_range && h.target != PANEL_TEMP_INVALID ? clamp_int(h.target, h.min, h.max) : 0;
    int current = has_range && h.current != PANEL_TEMP_INVALID ? clamp_int(h.current, h.min, h.max) : 0;
    lv_arc_set_value(heating_target_arc, has_range && h.target != PANEL_TEMP_INVALID ? target : h.min);
    lv_arc_set_value(heating_current_arc, has_range && h.current != PANEL_TEMP_INVALID ? current : h.min);
    lv_opa_t arc_opa = known && !stale ? LV_OPA_COVER : LV_OPA_40;
    lv_obj_set_style_arc_opa(heating_target_arc, arc_opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(heating_current_arc, arc_opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(heating_target_arc, heat_active ? UI_COLOR_HEAT : UI_COLOR_MUTED,
                               LV_PART_INDICATOR);

    if (known && h.target != PANEL_TEMP_INVALID) {
        lv_label_set_text_fmt(heating_target_value, "%.1f", h.target / 10.0);
    } else {
        lv_label_set_text(heating_target_value, "--.-");
    }
    if (known && h.current != PANEL_TEMP_INVALID) {
        lv_label_set_text_fmt(heating_current_value, "Now %.1f °C", h.current / 10.0);
    } else {
        lv_label_set_text(heating_current_value, "Now --.-");
    }

    const char *mode = !strcmp(h.mode, "heat") ? "Heat" : !strcmp(h.mode, "auto") ? "Auto" : "Off";
    lv_label_set_text_fmt(heating_mode, "Bedroom  |  %s", known ? mode : "Unknown");

    if (heating_request) {
        set_chip(heating_chip, "Waiting for Hive", UI_COLOR_WARN);
    } else if (!known) {
        set_chip(heating_chip, "Unavailable", UI_COLOR_MUTED);
    } else if (stale) {
        set_chip(heating_chip, "Stale", UI_COLOR_WARN);
    } else if (heating_failed) {
        set_chip(heating_chip, "Change unconfirmed", UI_COLOR_BAD);
    } else if (!strcmp(h.action, "heating")) {
        set_chip(heating_chip, "Heating", UI_COLOR_HEAT);
    } else if (!strcmp(h.action, "preheating")) {
        set_chip(heating_chip, "Preheating", UI_COLOR_HEAT);
    } else if (!heat_active) {
        set_chip(heating_chip, "Off", UI_COLOR_MUTED);
    } else {
        set_chip(heating_chip, "Idle", UI_COLOR_OK);
    }

    if (heating_can_adjust(state)) {
        lv_obj_remove_state(heating_adjust, LV_STATE_DISABLED);
        if (heating_popup) lv_obj_remove_state(heating_apply, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(heating_adjust, LV_STATE_DISABLED);
        if (heating_popup) lv_obj_add_state(heating_apply, LV_STATE_DISABLED);
    }
}

/* ---- climate --------------------------------------------------------- */

static void refresh_climate(lv_timer_t *timer)
{
    (void)timer;
    panel_mqtt_state_t state = panel_mqtt_state();
    bool online = state.connected && state.gateway_online;

    panel_reading_t t = state.temperature;
    bool temp_ok = t.valid && !panel_mqtt_reading_is_stale(t, online);
    if (temp_ok) {
        lv_color_t color = temperature_color(t.value);
        lv_label_set_text_fmt(temp_value, "%.1f", t.value);
        lv_label_set_text(temp_unit, t.unit[0] ? t.unit : "°C");
        lv_arc_set_value(temp_arc, clamp_int((int)(t.value * 10.0 + 0.5), TEMP_GAUGE_MIN, TEMP_GAUGE_MAX));
        lv_obj_set_style_arc_color(temp_arc, color, LV_PART_INDICATOR);
    } else {
        lv_label_set_text(temp_value, "--.-");
        lv_label_set_text(temp_unit, t.valid ? "stale" : "°C");
        lv_arc_set_value(temp_arc, TEMP_GAUGE_MIN);
    }

    panel_reading_t hum = state.humidity;
    bool hum_ok = hum.valid && !panel_mqtt_reading_is_stale(hum, online);
    lv_label_set_text_fmt(humidity_value, hum_ok ? "%.0f %%" : "-- %%", hum.value);
    lv_bar_set_value(humidity_bar, hum_ok ? clamp_int((int)(hum.value + 0.5), 0, 100) : 0, LV_ANIM_OFF);

    if (temp_ok || hum_ok) {
        set_chip(climate_chip, "Live", UI_COLOR_OK);
    } else if (t.valid || hum.valid) {
        set_chip(climate_chip, "Stale", UI_COLOR_WARN);
    } else {
        set_chip(climate_chip, "No data", UI_COLOR_MUTED);
    }

    refresh_lights(state);
    refresh_heating(state);
}

/* ---- construction ---------------------------------------------------- */

static lv_obj_t *create_card(lv_obj_t *content, int x, int y, int width, int height,
                             const char *title, const char *subtitle, lv_obj_t **subtitle_out)
{
    lv_obj_t *card = ui_card_create(content);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, width, height);
    lv_obj_t *name = add_label(card, &lv_font_montserrat_20, UI_COLOR_TEXT, title);
    lv_obj_set_pos(name, 20, 14);
    lv_obj_t *sub = add_label(card, &lv_font_montserrat_14, UI_COLOR_MUTED, subtitle);
    lv_obj_set_pos(sub, 20, 44);
    if (subtitle_out) {
        *subtitle_out = sub;
    }
    return card;
}

static void build_climate(lv_obj_t *content)
{
    lv_obj_t *card = create_card(content, CLIMATE_X, CARD_TOP, CLIMATE_W, CARD_HEIGHT,
                                 "Climate", "Bedroom", NULL);
    climate_chip = add_chip(card);

    temp_arc = create_gauge(card, 230, 16, 66, TEMP_GAUGE_MIN, TEMP_GAUGE_MAX);
    temp_value = add_centered(card, &lv_font_montserrat_48, UI_COLOR_TEXT, "--.-", 180, 0, 150);
    temp_unit = add_centered(card, &lv_font_montserrat_20, UI_COLOR_MUTED, "°C", 100, 0, 208);
    add_centered(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "0°", 40, -78, 276);
    add_centered(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "40°", 40, 78, 276);

    lv_obj_t *label = add_label(card, &lv_font_montserrat_16, UI_COLOR_MUTED, "Humidity");
    lv_obj_set_pos(label, 20, 332);
    humidity_value = add_label(card, &lv_font_montserrat_20, UI_COLOR_TEXT, "-- %");
    lv_obj_align(humidity_value, LV_ALIGN_TOP_RIGHT, -20, 328);
    humidity_bar = create_bar(card, CLIMATE_W - 40, 14);
    lv_obj_set_pos(humidity_bar, 20, 366);
    lv_obj_set_style_bg_color(humidity_bar, lv_color_hex(0x4fd1c5), LV_PART_INDICATOR);
}

static void build_heating(lv_obj_t *content)
{
    lv_obj_t *card = create_card(content, HEATING_X, CARD_TOP, HEATING_W, CARD_HEIGHT,
                                 "Heating", "Bedroom  |  Unknown", &heating_mode);
    heating_chip = add_chip(card);

    heating_target_arc = create_gauge(card, 250, 16, 66, 50, 320);
    lv_obj_set_style_arc_color(heating_target_arc, UI_COLOR_HEAT, LV_PART_INDICATOR);
    heating_current_arc = create_gauge(card, 190, 8, 66, 50, 320);
    lv_obj_set_style_arc_color(heating_current_arc, UI_COLOR_ACCENT, LV_PART_INDICATOR);

    add_centered(card, &lv_font_montserrat_14, UI_COLOR_HEAT, "TARGET", 120, 0, 150);
    heating_target_value = add_centered(card, &lv_font_montserrat_48, UI_COLOR_TEXT, "--.-", 180, 0, 170);
    heating_current_value = add_centered(card, &lv_font_montserrat_16, UI_COLOR_ACCENT, "Now --.-", 160, 0, 228);
    heating_min_label = add_centered(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "", 40, -88, 296);
    heating_max_label = add_centered(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "", 40, 88, 296);

    heating_adjust = ui_button_create(card, "Adjust target", HEATING_W - 40, 54);
    lv_obj_align(heating_adjust, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_add_event_cb(heating_adjust, open_heating, LV_EVENT_CLICKED, NULL);
}

static void build_lights(lv_obj_t *content)
{
    for (unsigned i = 0; i < PANEL_LIGHT_COUNT; ++i) {
        lv_obj_t *tile = lv_button_create(content);
        light_tiles[i] = tile;
        lv_obj_set_pos(tile, LIGHTS_X, CARD_TOP + i * (LIGHT_H + LIGHT_GAP));
        lv_obj_set_size(tile, LIGHTS_W, LIGHT_H);
        lv_obj_set_style_radius(tile, 18, 0);
        lv_obj_set_style_bg_color(tile, UI_COLOR_SURFACE, 0);
        lv_obj_set_style_bg_color(tile, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(tile, 2, 0);
        lv_obj_set_style_border_color(tile, UI_COLOR_BORDER, 0);
        lv_obj_set_style_shadow_width(tile, 0, 0);
        lv_obj_set_style_pad_all(tile, 0, 0);

        lv_obj_t *name = add_label(tile, &lv_font_montserrat_20, UI_COLOR_TEXT, light_names[i]);
        lv_obj_set_pos(name, 20, 14);
        light_states[i] = add_label(tile, &lv_font_montserrat_16, UI_COLOR_MUTED, "");
        lv_label_set_long_mode(light_states[i], LV_LABEL_LONG_DOT);
        lv_obj_set_width(light_states[i], LIGHTS_W - LIGHTS_PAD_R - 100);
        lv_obj_set_pos(light_states[i], 20, 46);

        lv_obj_t *swatch = lv_obj_create(tile);
        lv_obj_remove_style_all(swatch);
        light_swatches[i] = swatch;
        lv_obj_set_size(swatch, 40, 40);
        lv_obj_set_style_radius(swatch, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(swatch, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(swatch, UI_COLOR_SURFACE_ALT, 0);
        lv_obj_set_style_shadow_width(swatch, 28, 0);
        lv_obj_set_style_shadow_spread(swatch, 2, 0);
        lv_obj_set_clickable(swatch, false);
        lv_obj_align(swatch, LV_ALIGN_TOP_RIGHT, -LIGHTS_PAD_R, 14);

        lv_obj_t *caption = add_label(tile, &lv_font_montserrat_14, UI_COLOR_MUTED, "Brightness");
        lv_obj_set_pos(caption, 20, 104);
        light_levels[i] = add_label(tile, &lv_font_montserrat_14, UI_COLOR_TEXT, "--");
        lv_obj_align(light_levels[i], LV_ALIGN_TOP_RIGHT, -LIGHTS_PAD_R, 104);
        light_bars[i] = create_bar(tile, LIGHTS_W - 20 - LIGHTS_PAD_R, 12);
        lv_obj_set_pos(light_bars[i], 20, 130);
        lv_obj_t *hint = add_label(tile, &lv_font_montserrat_14, UI_COLOR_MUTED, "Tap to switch  |  Hold to adjust");
        lv_obj_set_pos(hint, 20, LIGHT_H - 34);

        lv_obj_add_event_cb(tile, toggle_light, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(tile, open_light_popup, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)i);
    }
}

static void build_content(lv_obj_t *content)
{
    build_climate(content);
    build_heating(content);
    build_lights(content);
}

void page_home_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Home",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_CAMERA_RECORDER, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_CAMERAS},
        .right_tab = {UI_ICON_DEVICES, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_DEVICES},
    });
    home_screen = page.screen;
    ui_nav_register(UI_SCREEN_HOME, home_screen, UI_SCREEN_HOME, UI_NAV_AXIS_VERTICAL);
    build_content(page.content);
    refresh_climate(NULL);
    lv_timer_create(refresh_climate, 1000, NULL);
}

