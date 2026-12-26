#include "ui_idle.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board_waveshare_7b.h"
#include "esp_log.h"
#include "settings_store.h"
#include "ui_alerts.h"
#include "ui_theme.h"
#include "ui_weather.h"

#define MIN_VALID_YEAR 2024
#define DIM_PERCENT 30 /* of the saved brightness, never below 5 */

/* Seven-segment digits drawn from rounded bars: crisp at any size and no big font needed. */
#define DIGIT_W 130
#define DIGIT_H 240
#define BAR 24
#define DIGIT_GAP 24
#define COLON_W 56
#define CLOCK_W (4 * DIGIT_W + 2 * DIGIT_GAP + COLON_W)
#define NO_TIME 0xff

static lv_obj_t *screen;
static lv_obj_t *content; /* moved a few pixels each minute so no pixel stays lit for hours */
static lv_obj_t *clock_face;
static lv_obj_t *date_label;
static lv_obj_t *weather_icon;
static lv_obj_t *weather_label;
static lv_obj_t *alert_dot;
static lv_obj_t *alert_label;
/* CLOCK: the dim clock. OFF: night, backlight off. */
typedef enum { MODE_NONE, MODE_CLOCK, MODE_OFF } idle_mode_t;
static idle_mode_t mode;
static bool preview; /* shown from Settings: ignore night mode until dismissed */
static uint8_t restore_brightness;
static int drawn_minute = -1;
static bool colon_on = true;
static lv_timer_t *blink_timer;

static const char *TAG = "ui_idle";

/* Segments a b c d e f g as bits 0-6. */
static const uint8_t digit_segments[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};

static void bar(lv_layer_t *layer, int x1, int y1, int x2, int y2)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color = lv_color_white();
    dsc.width = BAR;
    dsc.round_start = dsc.round_end = 1;
    dsc.p1.x = x1;
    dsc.p1.y = y1;
    dsc.p2.x = x2;
    dsc.p2.y = y2;
    lv_draw_line(layer, &dsc);
}

static void draw_digit(lv_layer_t *layer, int x, int y, int value)
{
    const int u = BAR / 2, cut = u + 4; /* bars stop short of the joints so neighbours do not touch */
    const int left = x + u, right = x + DIGIT_W - u, top = y + u, middle = y + DIGIT_H / 2, bottom = y + DIGIT_H - u;
    const uint8_t on = value >= 0 && value <= 9 ? digit_segments[value] : 0x40; /* otherwise a dash */
    if (on & 0x01) bar(layer, left + cut, top, right - cut, top);
    if (on & 0x02) bar(layer, right, top + cut, right, middle - cut);
    if (on & 0x04) bar(layer, right, middle + cut, right, bottom - cut);
    if (on & 0x08) bar(layer, left + cut, bottom, right - cut, bottom);
    if (on & 0x10) bar(layer, left, middle + cut, left, bottom - cut);
    if (on & 0x20) bar(layer, left, top + cut, left, middle - cut);
    if (on & 0x40) bar(layer, left + cut, middle, right - cut, middle);
}

static void draw_clock(lv_event_t *event)
{
    lv_obj_t *face = lv_event_get_target_obj(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(face, &area);
    const uintptr_t packed = (uintptr_t)lv_obj_get_user_data(face); /* hour << 8 | minute, or NO_TIME */
    const bool known = packed != NO_TIME;
    const int hour = known ? (int)(packed >> 8) : -1, minute = known ? (int)(packed & 0xff) : -1;
    const int digits[4] = {known ? hour / 10 : -1, known ? hour % 10 : -1, known ? minute / 10 : -1,
                           known ? minute % 10 : -1};
    int x = area.x1;
    for (int i = 0; i < 4; ++i) {
        draw_digit(layer, x, area.y1, digits[i]);
        x += DIGIT_W + (i == 1 ? COLON_W : DIGIT_GAP);
        if (i == 1 && colon_on) {
            lv_draw_rect_dsc_t dot;
            lv_draw_rect_dsc_init(&dot);
            dot.bg_color = lv_color_white();
            dot.bg_opa = LV_OPA_COVER;
            dot.radius = LV_RADIUS_CIRCLE;
            const int cx = x - COLON_W / 2, r = BAR / 2 + 1;
            for (int k = 0; k < 2; ++k) {
                const int cy = area.y1 + DIGIT_H * (k ? 3 : 1) / 4;
                const lv_area_t spot = {cx - r, cy - r, cx + r - 1, cy + r - 1};
                lv_draw_rect(layer, &dot, &spot);
            }
        }
    }
}

/* The colon blinks once a second: on for half a second, off for half. */
static void blink(lv_timer_t *timer)
{
    (void)timer;
    colon_on = !colon_on;
    lv_area_t area;
    lv_obj_get_coords(clock_face, &area);
    area.x1 += 2 * DIGIT_W + DIGIT_GAP;
    area.x2 = area.x1 + COLON_W - 1;
    lv_obj_invalidate_area(clock_face, &area);
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int y)
{
    lv_obj_t *label = ui_label_create(parent, font, color, "");
    lv_obj_set_width(label, 900);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, y);
    return label;
}

/* Re-center a row made of an icon and a label under the clock. */
static void place_row(lv_obj_t *icon, lv_obj_t *label, int y)
{
    lv_obj_update_layout(label);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(label, LV_SIZE_CONTENT);
    lv_obj_update_layout(label);
    const int width = lv_obj_get_width(label) + 48;
    const int left = (1024 - width) / 2;
    lv_obj_set_pos(icon, left, y);
    lv_obj_set_pos(label, left + 48, y + 4);
}

static void refresh(void)
{
    time_t now = time(NULL);
    struct tm local;
    const bool known = localtime_r(&now, &local) && local.tm_year + 1900 >= MIN_VALID_YEAR;
    const uintptr_t packed = known ? ((uintptr_t)local.tm_hour << 8 | (uintptr_t)local.tm_min) : NO_TIME;
    if ((uintptr_t)lv_obj_get_user_data(clock_face) != packed) {
        lv_obj_set_user_data(clock_face, (void *)packed);
        lv_obj_invalidate(clock_face);
    }
    char text[64] = "Time not set";
    if (known) strftime(text, sizeof(text), "%A %d %B  %Z", &local);
    ui_label_set(date_label, text);

    if (known && local.tm_min != drawn_minute) { /* drift by a few pixels each minute */
        drawn_minute = local.tm_min;
        lv_obj_set_pos(content, ((local.tm_min % 5) - 2) * 5, (((local.tm_min / 5) % 5) - 2) * 4);
    }

    const panel_weather_t *weather = ui_weather_snapshot();
    const panel_mqtt_state_t state = panel_mqtt_state();
    const bool have_weather = weather && panel_mqtt_weather_has_now(weather) &&
                              !panel_mqtt_weather_is_stale(weather, state.connected && state.gateway_online);
    ui_hidden_set(weather_icon, !have_weather);
    ui_hidden_set(weather_label, !have_weather);
    if (have_weather) {
        char temperature[8];
        ui_weather_format_temp(temperature, sizeof(temperature), weather->now.temp);
        snprintf(text, sizeof(text), "%s   %s", temperature, panel_mqtt_weather_text(weather->now.condition));
        ui_weather_icon_set(weather_icon, weather->now.condition);
        if (strcmp(lv_label_get_text(weather_label), text)) { /* re-centre only when the text changes */
            lv_label_set_text(weather_label, text);
            place_row(weather_icon, weather_label, 444);
        }
    }

    const ui_alerts_summary_t *alerts = ui_alerts_poll();
    if (alerts->count && alerts->top) {
        const lv_color_t color = alerts->top->severity == PANEL_ALERT_CRIT ? UI_COLOR_BAD :
                                 alerts->top->severity == PANEL_ALERT_WARN ? UI_COLOR_WARN : UI_COLOR_ACCENT;
        if (alerts->count > 1) snprintf(text, sizeof(text), "%s   +%u more", alerts->top->text, alerts->count - 1);
        else snprintf(text, sizeof(text), "%s", alerts->top->text);
        lv_obj_set_style_bg_color(alert_dot, color, 0);
        lv_obj_set_style_text_color(alert_label, color, 0);
        if (strcmp(lv_label_get_text(alert_label), text)) {
            lv_label_set_text(alert_label, text);
            lv_obj_update_layout(alert_label);
            const int width = lv_obj_get_width(alert_label) + 30;
            lv_obj_set_pos(alert_dot, (1024 - width) / 2, 523);
            lv_obj_set_pos(alert_label, (1024 - width) / 2 + 30, 514);
        }
    }
    ui_hidden_set(alert_dot, !alerts->count);
    ui_hidden_set(alert_label, !alerts->count);
}

/* Night is the local hours from night_start up to night_end, across midnight when the end is earlier. */
static bool is_night(void)
{
    const app_settings_t *settings = settings_store_get();
    if (!settings->night_on || settings->night_start == settings->night_end) return false;
    time_t now = time(NULL);
    struct tm local;
    if (!localtime_r(&now, &local) || local.tm_year + 1900 < MIN_VALID_YEAR) return false;
    const int hour = local.tm_hour;
    return settings->night_start < settings->night_end
               ? hour >= settings->night_start && hour < settings->night_end
               : hour >= settings->night_start || hour < settings->night_end;
}

static idle_mode_t desired_mode(void)
{
    return !preview && is_night() ? MODE_OFF : MODE_CLOCK;
}

static void log_failure(const char *what, esp_err_t err)
{
    if (err != ESP_OK) ESP_LOGE(TAG, "%s: %s", what, esp_err_to_name(err));
}

static void enter(idle_mode_t next)
{
    if (next == mode) return;
    if (blink_timer) {
        lv_timer_delete(blink_timer);
        blink_timer = NULL;
    }
    if (next == MODE_OFF) {
        ui_hidden_set(content, true);
        log_failure("Backlight off", board_waveshare_7b_set_backlight(false));
    } else {
        if (mode == MODE_OFF) log_failure("Backlight on", board_waveshare_7b_set_backlight(true));
        drawn_minute = -1;
        colon_on = true;
        refresh();
        ui_hidden_set(content, false);
        blink_timer = lv_timer_create(blink, 500, NULL);
        const uint8_t dim = (uint8_t)(restore_brightness * DIM_PERCENT / 100);
        log_failure("Dim backlight", board_waveshare_7b_set_brightness(dim < 5 ? 5 : dim));
    }
    mode = next;
}

static void hide(void)
{
    if (mode == MODE_NONE) return;
    const bool was_off = mode == MODE_OFF;
    mode = MODE_NONE;
    preview = false;
    if (blink_timer) {
        lv_timer_delete(blink_timer);
        blink_timer = NULL;
    }
    ui_hidden_set(screen, true);
    ui_hidden_set(content, false);
    if (was_off) log_failure("Backlight on", board_waveshare_7b_set_backlight(true));
    log_failure("Restore brightness", board_waveshare_7b_set_brightness(restore_brightness));
}

static void touched(lv_event_t *event)
{
    (void)event;
    hide(); /* the touch ends here: it was on the idle screen, not on the page beneath */
}

static void start(bool force_clock)
{
    if (!screen || mode != MODE_NONE) return;
    restore_brightness = settings_store_get()->brightness;
    preview = force_clock;
    ui_hidden_set(screen, false);
    lv_obj_move_foreground(screen);
    enter(desired_mode());
}

void ui_idle_show(void)
{
    start(true);
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    if (mode != MODE_NONE) {
        /* Night can begin or end while the idle screen is up. */
        enter(desired_mode());
        if (mode == MODE_CLOCK) refresh();
        return;
    }
    const uint8_t minutes = settings_store_get()->idle_minutes;
    if (minutes && lv_display_get_inactive_time(NULL) >= (uint32_t)minutes * 60000u) {
        start(false);
    }
}

void ui_idle_init(void)
{
    screen = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(screen);
    lv_obj_set_size(screen, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_clickable(screen, true);
    lv_obj_set_scrollable(screen, false);
    lv_obj_add_event_cb(screen, touched, LV_EVENT_RELEASED, NULL);

    content = lv_obj_create(screen);
    lv_obj_remove_style_all(content);
    lv_obj_set_size(content, 1024, 600);
    lv_obj_set_clickable(content, false);
    lv_obj_set_event_bubble(content, true);

    clock_face = lv_obj_create(content);
    lv_obj_remove_style_all(clock_face);
    lv_obj_set_size(clock_face, CLOCK_W, DIGIT_H);
    lv_obj_set_pos(clock_face, (1024 - CLOCK_W) / 2, 70);
    lv_obj_set_clickable(clock_face, false);
    lv_obj_set_user_data(clock_face, (void *)(uintptr_t)NO_TIME);
    lv_obj_add_event_cb(clock_face, draw_clock, LV_EVENT_DRAW_MAIN_END, NULL);

    date_label = make_label(content, &lv_font_montserrat_32, UI_COLOR_MUTED, 372);
    weather_icon = ui_weather_icon_create(content, 40, lv_color_black());
    weather_label = ui_label_create(content, &lv_font_montserrat_24, UI_COLOR_MUTED, "");
    alert_dot = lv_obj_create(content);
    lv_obj_remove_style_all(alert_dot);
    lv_obj_set_size(alert_dot, 14, 14);
    lv_obj_set_style_radius(alert_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(alert_dot, LV_OPA_COVER, 0);
    alert_label = ui_label_create(content, &lv_font_montserrat_24, UI_COLOR_BAD, "");

    ui_hidden_set(screen, true);
    lv_timer_create(tick, 1000, NULL);
}
