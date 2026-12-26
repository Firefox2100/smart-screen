#include "ui_weather.h"

#include <stdio.h>

#include "esp_heap_caps.h"
#include "ui_theme.h"

#define SUN_COLOR lv_color_hex(0xffc83d)
#define CLOUD_COLOR lv_color_hex(0xc3cddd)
#define DARK_CLOUD_COLOR lv_color_hex(0x8794ab)
#define MOON_COLOR lv_color_hex(0xdfe6f2)
#define SNOW_COLOR lv_color_hex(0xeaf6ff)

#define CARD_HOURS 6        /* hourly columns on the Home card, two hours apart */
#define CARD_HOUR_STEP 2

static lv_obj_t *popup;

/* ---- icons ----------------------------------------------------------- */

typedef struct {
    lv_layer_t *layer;
    int x, y, size;
} canvas_t;

/* Coordinates are on a 64 x 64 grid. */
#define SX(c, v) ((c)->x + (v) * (c)->size / 64)
#define SY(c, v) ((c)->y + (v) * (c)->size / 64)

static void disc(const canvas_t *c, int cx, int cy, int radius, lv_color_t color)
{
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    dsc.bg_opa = LV_OPA_COVER;
    dsc.radius = LV_RADIUS_CIRCLE;
    const lv_area_t area = {SX(c, cx - radius), SY(c, cy - radius), SX(c, cx + radius) - 1, SY(c, cy + radius) - 1};
    lv_draw_rect(c->layer, &dsc, &area);
}

static void bar(const canvas_t *c, int x1, int y1, int x2, int y2, int radius, lv_color_t color)
{
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    dsc.bg_opa = LV_OPA_COVER;
    dsc.radius = radius * c->size / 64;
    const lv_area_t area = {SX(c, x1), SY(c, y1), SX(c, x2) - 1, SY(c, y2) - 1};
    lv_draw_rect(c->layer, &dsc, &area);
}

static void stroke(const canvas_t *c, int x1, int y1, int x2, int y2, int width, lv_color_t color)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color = color;
    dsc.width = width * c->size / 64 > 0 ? width * c->size / 64 : 1;
    dsc.round_start = dsc.round_end = 1;
    dsc.p1.x = SX(c, x1);
    dsc.p1.y = SY(c, y1);
    dsc.p2.x = SX(c, x2);
    dsc.p2.y = SY(c, y2);
    lv_draw_line(c->layer, &dsc);
}

static void cloud(const canvas_t *c, int dx, int dy, lv_color_t color)
{
    disc(c, dx + 22, dy + 36, 11, color);
    disc(c, dx + 35, dy + 29, 15, color);
    disc(c, dx + 48, dy + 38, 10, color);
    bar(c, dx + 12, dy + 36, dx + 58, dy + 49, 6, color);
}

static void sun(const canvas_t *c, int cx, int cy, int radius)
{
    disc(c, cx, cy, radius, SUN_COLOR);
    static const int8_t ray[8][2] = {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
    for (unsigned i = 0; i < 8; ++i) {
        const int diagonal = ray[i][0] && ray[i][1];
        const int near = radius + 4, far = radius + 9;
        const int n = diagonal ? near * 7 / 10 : near, f = diagonal ? far * 7 / 10 : far;
        stroke(c, cx + ray[i][0] * n, cy + ray[i][1] * n, cx + ray[i][0] * f, cy + ray[i][1] * f, 3, SUN_COLOR);
    }
}

static void drops(const canvas_t *c, int count, lv_color_t color, int width)
{
    for (int i = 0; i < count; ++i) {
        const int x = count == 2 ? 26 + i * 16 : 20 + i * 14;
        stroke(c, x + 4, 48, x, 58, width, color);
    }
}

static void dots(const canvas_t *c, lv_color_t color)
{
    for (int i = 0; i < 3; ++i) disc(c, 22 + i * 14, 55 - (i % 2) * 3, 3, color);
}

static void bolt(const canvas_t *c)
{
    stroke(c, 34, 44, 28, 54, 4, SUN_COLOR);
    stroke(c, 28, 54, 38, 54, 4, SUN_COLOR);
    stroke(c, 38, 54, 32, 63, 4, SUN_COLOR);
}

static void draw_icon(lv_event_t *event)
{
    lv_obj_t *icon = lv_event_get_target_obj(event);
    lv_area_t area;
    lv_obj_get_coords(icon, &area);
    const canvas_t canvas = {lv_event_get_layer(event), area.x1, area.y1, lv_obj_get_width(icon)};
    const canvas_t *c = &canvas;
    const panel_wx_condition_t condition = (panel_wx_condition_t)(uintptr_t)lv_obj_get_user_data(icon);
    switch (condition) {
    case PANEL_WX_SUNNY:
        sun(c, 32, 32, 14);
        break;
    case PANEL_WX_CLEAR_NIGHT:
        disc(c, 30, 32, 20, MOON_COLOR);
        disc(c, 42, 25, 17, lv_obj_get_style_bg_color(icon, LV_PART_MAIN));
        break;
    case PANEL_WX_PARTLY_CLOUDY:
        sun(c, 22, 22, 9);
        cloud(c, 4, 6, CLOUD_COLOR);
        break;
    case PANEL_WX_RAIN:
        cloud(c, 0, -6, DARK_CLOUD_COLOR);
        drops(c, 3, UI_COLOR_ACCENT, 3);
        break;
    case PANEL_WX_POURING:
        cloud(c, 0, -8, DARK_CLOUD_COLOR);
        drops(c, 3, UI_COLOR_ACCENT, 5);
        break;
    case PANEL_WX_SNOW:
        cloud(c, 0, -6, CLOUD_COLOR);
        dots(c, SNOW_COLOR);
        break;
    case PANEL_WX_SLEET:
        cloud(c, 0, -6, DARK_CLOUD_COLOR);
        drops(c, 2, UI_COLOR_ACCENT, 3);
        disc(c, 48, 54, 3, SNOW_COLOR);
        break;
    case PANEL_WX_STORM:
        cloud(c, 0, -8, DARK_CLOUD_COLOR);
        bolt(c);
        break;
    case PANEL_WX_FOG:
        cloud(c, 0, -10, DARK_CLOUD_COLOR);
        stroke(c, 14, 46, 50, 46, 4, UI_COLOR_MUTED);
        stroke(c, 20, 56, 56, 56, 4, UI_COLOR_MUTED);
        break;
    case PANEL_WX_WINDY:
        stroke(c, 10, 24, 44, 24, 4, CLOUD_COLOR);
        stroke(c, 10, 34, 54, 34, 4, CLOUD_COLOR);
        stroke(c, 10, 44, 38, 44, 4, CLOUD_COLOR);
        break;
    case PANEL_WX_CLOUDY:
        cloud(c, 0, 0, CLOUD_COLOR);
        break;
    case PANEL_WX_UNKNOWN:
    default:
        cloud(c, 0, 0, DARK_CLOUD_COLOR);
        break;
    }
}

lv_obj_t *ui_weather_icon_create(lv_obj_t *parent, int size, lv_color_t background)
{
    lv_obj_t *icon = lv_obj_create(parent);
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, size, size);
    lv_obj_set_style_bg_color(icon, background, 0); /* read back for the moon cut-out; never painted */
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_set_clickable(icon, false);
    lv_obj_set_scrollable(icon, false);
    lv_obj_set_event_bubble(icon, true);
    lv_obj_add_event_cb(icon, draw_icon, LV_EVENT_DRAW_MAIN_END, NULL);
    return icon;
}

void ui_weather_icon_set(lv_obj_t *icon, panel_wx_condition_t condition)
{
    if ((panel_wx_condition_t)(uintptr_t)lv_obj_get_user_data(icon) == condition) return;
    lv_obj_set_user_data(icon, (void *)(uintptr_t)condition);
    lv_obj_invalidate(icon);
}

const panel_weather_t *ui_weather_snapshot(void)
{
    static panel_weather_t *copy;
    if (!copy) copy = heap_caps_malloc(sizeof(*copy), MALLOC_CAP_SPIRAM);
    if (copy) panel_mqtt_get_weather(copy);
    return copy;
}

/* ---- formatting ------------------------------------------------------ */

/* Whole degrees with a sign only for negatives, e.g. "12°"; "--" when unknown. */
void ui_weather_format_temp(char *out, size_t size, int16_t tenths)
{
    if (tenths == PANEL_WX_NONE) {
        snprintf(out, size, "--");
        return;
    }
    const int whole = tenths >= 0 ? (tenths + 5) / 10 : -((-tenths + 5) / 10);
    snprintf(out, size, "%d°", whole);
}

/* ---- Home card ------------------------------------------------------- */

typedef struct {
    lv_obj_t *icon, *temp, *condition, *detail;
    struct {
        lv_obj_t *hour, *icon, *temp, *rain;
    } column[CARD_HOURS];
} card_t;

static card_t *card;

static void open_popup(lv_event_t *event)
{
    (void)event;
    ui_weather_open();
}

lv_obj_t *ui_weather_card_create(lv_obj_t *parent, int x, int y, int width, int height)
{
    lv_obj_t *root = ui_card_create(parent);
    lv_obj_set_pos(root, x, y);
    lv_obj_set_size(root, width, height);
    lv_obj_set_clickable(root, true);
    lv_obj_set_style_bg_color(root, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
    lv_obj_add_event_cb(root, open_popup, LV_EVENT_CLICKED, NULL);
    if (!card) card = heap_caps_calloc(1, sizeof(*card), MALLOC_CAP_SPIRAM);
    if (!card) return root;

    card->icon = ui_weather_icon_create(root, 72, UI_COLOR_SURFACE);
    lv_obj_set_pos(card->icon, 20, 18);
    card->temp = ui_label_create(root, &lv_font_montserrat_48, UI_COLOR_TEXT, "--");
    lv_obj_set_pos(card->temp, 108, 10);
    card->condition = ui_label_create(root, &lv_font_montserrat_20, UI_COLOR_TEXT, "Waiting for weather");
    lv_obj_set_pos(card->condition, 108, 66);
    card->detail = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_set_width(card->detail, 250);
    lv_label_set_long_mode(card->detail, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(card->detail, 20, height - 40);

    const int first = 300, step = (width - first - 16) / CARD_HOURS;
    for (int i = 0; i < CARD_HOURS; ++i) {
        const int cx = first + i * step;
        lv_obj_t *hour = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
        lv_obj_set_width(hour, step);
        lv_obj_set_style_text_align(hour, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(hour, cx, 16);
        lv_obj_t *icon = ui_weather_icon_create(root, 32, UI_COLOR_SURFACE);
        lv_obj_set_pos(icon, cx + (step - 32) / 2, 40);
        lv_obj_t *temp = ui_label_create(root, &lv_font_montserrat_16, UI_COLOR_TEXT, "");
        lv_obj_set_width(temp, step);
        lv_obj_set_style_text_align(temp, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(temp, cx, 80);
        lv_obj_t *rain = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_ACCENT, "");
        lv_obj_set_width(rain, step);
        lv_obj_set_style_text_align(rain, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(rain, cx, 106);
        card->column[i].hour = hour;
        card->column[i].icon = icon;
        card->column[i].temp = temp;
        card->column[i].rain = rain;
    }
    return root;
}

void ui_weather_card_refresh(const panel_weather_t *weather, bool online)
{
    if (!card) return;
    const bool have = panel_mqtt_weather_has_now(weather);
    const bool stale = panel_mqtt_weather_is_stale(weather, online);
    char text[48], high[8], low[8], feels[8];

    ui_weather_format_temp(text, sizeof(text), have ? weather->now.temp : PANEL_WX_NONE);
    ui_label_set(card->temp, text);
    lv_obj_set_style_text_color(card->temp, have && !stale ? UI_COLOR_TEXT : UI_COLOR_MUTED, 0);
    ui_weather_icon_set(card->icon, have ? weather->now.condition : PANEL_WX_UNKNOWN);
    lv_obj_set_style_opa(card->icon, have && !stale ? LV_OPA_COVER : LV_OPA_40, 0);

    if (!have) {
        ui_label_set(card->condition, weather->status == PANEL_DEVICE_OFFLINE ? "Weather unavailable"
                                                                                    : "Waiting for weather");
        lv_obj_set_style_text_color(card->condition, UI_COLOR_MUTED, 0);
        ui_label_set(card->detail, "");
    } else {
        ui_label_set(card->condition, stale ? "Out of date" : panel_mqtt_weather_text(weather->now.condition));
        lv_obj_set_style_text_color(card->condition, stale ? UI_COLOR_WARN : UI_COLOR_TEXT, 0);
        ui_weather_format_temp(feels, sizeof(feels), weather->now.feels);
        ui_weather_format_temp(high, sizeof(high), weather->day_count ? weather->days[0].high : PANEL_WX_NONE);
        ui_weather_format_temp(low, sizeof(low), weather->day_count ? weather->days[0].low : PANEL_WX_NONE);
        snprintf(text, sizeof(text), "Feels %s   H %s  L %s", feels, high, low);
        ui_label_set(card->detail, text);
    }

    for (int i = 0; i < CARD_HOURS; ++i) {
        const unsigned index = i * CARD_HOUR_STEP;
        const bool shown = have && index < weather->hour_count;
        const panel_wx_hour_t *hour = &weather->hours[shown ? index : 0];
        lv_obj_t *const items[4] = {card->column[i].hour, card->column[i].icon, card->column[i].temp,
                                    card->column[i].rain};
        for (unsigned k = 0; k < 4; ++k) ui_hidden_set(items[k], !shown);
        if (!shown) continue;
        snprintf(text, sizeof(text), "%02d:00", hour->hour);
        ui_label_set(card->column[i].hour, text);
        ui_weather_icon_set(card->column[i].icon, hour->condition);
        ui_weather_format_temp(text, sizeof(text), hour->temp);
        ui_label_set(card->column[i].temp, text);
        snprintf(text, sizeof(text), "%d%%", hour->rain);
        ui_label_set(card->column[i].rain, hour->rain >= 20 ? text : "");
        lv_obj_set_style_opa(card->column[i].icon, stale ? LV_OPA_40 : LV_OPA_COVER, 0);
    }
}

/* ---- footer badge ---------------------------------------------------- */

lv_obj_t *ui_weather_badge_create(lv_obj_t *parent, int x, int width, int height)
{
    lv_obj_t *area = lv_obj_create(parent);
    lv_obj_remove_style_all(area);
    lv_obj_set_pos(area, x, 2);
    lv_obj_set_size(area, width, height);
    lv_obj_set_style_bg_color(area, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_bg_opa(area, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_clickable(area, true);
    lv_obj_set_scrollable(area, false);
    lv_obj_add_event_cb(area, open_popup, LV_EVENT_CLICKED, NULL);
    lv_obj_t *icon = ui_weather_icon_create(area, 36, UI_COLOR_SURFACE);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_t *label = ui_label_create(area, &lv_font_montserrat_24, UI_COLOR_MUTED, "--");
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 54, 0);
    return area;
}

void ui_weather_badge_refresh(lv_obj_t *badge, const panel_weather_t *weather, bool online)
{
    const bool have = panel_mqtt_weather_has_now(weather);
    const bool fresh = have && !panel_mqtt_weather_is_stale(weather, online);
    char text[8];
    ui_weather_format_temp(text, sizeof(text), have ? weather->now.temp : PANEL_WX_NONE);
    lv_obj_t *icon = lv_obj_get_child(badge, 0);
    lv_obj_t *label = lv_obj_get_child(badge, 1);
    ui_weather_icon_set(icon, have ? weather->now.condition : PANEL_WX_UNKNOWN);
    lv_obj_set_style_opa(icon, fresh ? LV_OPA_COVER : LV_OPA_40, 0);
    ui_label_set(label, text);
    ui_text_color_set(label, fresh ? UI_COLOR_TEXT : UI_COLOR_MUTED);
}

/* ---- forecast popup -------------------------------------------------- */

static void close_popup(lv_event_t *event)
{
    (void)event;
    if (!popup) return;
    lv_obj_delete_async(popup);
    popup = NULL;
}

static lv_obj_t *make_chart(lv_obj_t *parent, int x, int y, int width, int height, lv_chart_type_t type)
{
    lv_obj_t *chart = lv_chart_create(parent);
    lv_obj_set_size(chart, width, height);
    lv_obj_set_pos(chart, x, y);
    lv_obj_set_clickable(chart, false);
    lv_chart_set_type(chart, type);
    lv_chart_set_point_count(chart, PANEL_WEATHER_HOURS);
    lv_chart_set_div_line_count(chart, 3, 0);
    lv_obj_set_style_bg_color(chart, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(chart, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(chart, 1, 0);
    lv_obj_set_style_radius(chart, 8, 0);
    lv_obj_set_style_pad_all(chart, 8, 0);
    lv_obj_set_style_pad_column(chart, 3, 0);
    lv_obj_set_style_line_color(chart, UI_COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_line_width(chart, 1, LV_PART_MAIN);
    lv_obj_set_style_size(chart, 0, 0, LV_PART_INDICATOR);
    return chart;
}

static void add_stat(lv_obj_t *parent, int x, const char *name, const char *value)
{
    lv_obj_t *label = ui_label_create(parent, &lv_font_montserrat_14, UI_COLOR_MUTED, name);
    lv_obj_set_pos(label, x, 20);
    lv_obj_t *text = ui_label_create(parent, &lv_font_montserrat_20, UI_COLOR_TEXT, value);
    lv_obj_set_pos(text, x, 42);
}

void ui_weather_open(void)
{
    if (popup) return;
    const panel_weather_t *weather = ui_weather_snapshot();
    if (!weather) return;
    const panel_mqtt_state_t state = panel_mqtt_state();
    const bool stale = panel_mqtt_weather_is_stale(weather, state.connected && state.gateway_online);
    char text[48], other[8];

    popup = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(popup);
    lv_obj_set_size(popup, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(popup, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(popup, LV_OPA_70, 0);
    lv_obj_set_clickable(popup, true);
    lv_obj_add_event_cb(popup, close_popup, LV_EVENT_CLICKED, NULL);

    lv_obj_t *dialog = lv_obj_create(popup);
    lv_obj_set_size(dialog, 940, 560);
    lv_obj_center(dialog);
    lv_obj_set_scrollable(dialog, false);
    lv_obj_set_style_radius(dialog, 24, 0);
    lv_obj_set_style_bg_color(dialog, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_opa(dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dialog, 1, 0);
    lv_obj_set_style_border_color(dialog, UI_COLOR_BORDER, 0);
    lv_obj_set_style_pad_all(dialog, 0, 0);

    const bool have = panel_mqtt_weather_has_now(weather);
    lv_obj_t *icon = ui_weather_icon_create(dialog, 72, UI_COLOR_SURFACE);
    lv_obj_set_pos(icon, 30, 16);
    ui_weather_icon_set(icon, have ? weather->now.condition : PANEL_WX_UNKNOWN);
    ui_weather_format_temp(text, sizeof(text), have ? weather->now.temp : PANEL_WX_NONE);
    lv_obj_t *temp = ui_label_create(dialog, &lv_font_montserrat_48, UI_COLOR_TEXT, text);
    lv_obj_set_pos(temp, 118, 10);
    lv_obj_t *condition = ui_label_create(dialog, &lv_font_montserrat_20, stale ? UI_COLOR_WARN : UI_COLOR_TEXT,
                                          !have ? "Weather unavailable" : stale ? "Out of date"
                                                                                : panel_mqtt_weather_text(weather->now.condition));
    lv_obj_set_pos(condition, 118, 66);

    if (have) {
        ui_weather_format_temp(other, sizeof(other), weather->now.feels);
        add_stat(dialog, 300, "Feels like", other);
        snprintf(text, sizeof(text), weather->now.humidity >= 0 ? "%d%%" : "--", weather->now.humidity);
        add_stat(dialog, 430, "Humidity", text);
        if (weather->now.wind >= 0 && weather->now.gust >= 0) snprintf(text, sizeof(text), "%d (%d) km/h", weather->now.wind, weather->now.gust);
        else if (weather->now.wind >= 0) snprintf(text, sizeof(text), "%d km/h", weather->now.wind);
        else snprintf(text, sizeof(text), "--");
        add_stat(dialog, 560, "Wind (gusts)", text);
        snprintf(text, sizeof(text), weather->now.uv >= 0 ? "%d" : "--", weather->now.uv);
        add_stat(dialog, 740, "UV", text);
    }

    const int left = 30, width = 940 - 60, top = 116;
    lv_obj_t *caption = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_MUTED, "Temperature, next 24 hours");
    lv_obj_set_pos(caption, left, top);
    lv_obj_t *temperature = make_chart(dialog, left, top + 22, width, 86, LV_CHART_TYPE_LINE);
    lv_obj_t *rain_caption = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_MUTED, "Chance of rain");
    lv_obj_set_pos(rain_caption, left, top + 116);
    lv_obj_t *rain = make_chart(dialog, left, top + 138, width, 70, LV_CHART_TYPE_BAR);
    lv_chart_set_axis_range(rain, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_obj_set_style_radius(rain, 3, LV_PART_ITEMS);

    lv_chart_series_t *temperature_series = lv_chart_add_series(temperature, UI_COLOR_HEAT, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_series_t *rain_series = lv_chart_add_series(rain, UI_COLOR_ACCENT, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(temperature, temperature_series, LV_CHART_POINT_NONE);
    lv_chart_set_all_values(rain, rain_series, LV_CHART_POINT_NONE);
    int low = 1000, high = -1000;
    for (unsigned i = 0; i < weather->hour_count; ++i) {
        if (weather->hours[i].temp == PANEL_WX_NONE) continue;
        if (weather->hours[i].temp < low) low = weather->hours[i].temp;
        if (weather->hours[i].temp > high) high = weather->hours[i].temp;
    }
    if (low > high) low = high = 0;
    lv_chart_set_axis_range(temperature, LV_CHART_AXIS_PRIMARY_Y, low / 10 - 2, (high + 9) / 10 + 2);
    for (unsigned i = 0; i < weather->hour_count; ++i) {
        if (weather->hours[i].temp != PANEL_WX_NONE) {
            lv_chart_set_series_value_by_id(temperature, temperature_series, i, weather->hours[i].temp / 10);
        }
        if (weather->hours[i].rain >= 0) lv_chart_set_series_value_by_id(rain, rain_series, i, weather->hours[i].rain);
    }
    lv_chart_refresh(temperature);
    lv_chart_refresh(rain);
    if (weather->hour_count) {
        snprintf(text, sizeof(text), "%02d:00", weather->hours[0].hour);
        lv_obj_t *first = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_MUTED, text);
        lv_obj_set_pos(first, left, top + 212);
        snprintf(text, sizeof(text), "%d%s to %d%s", low / 10, "°", (high + 9) / 10, "°");
        lv_obj_t *range = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_HEAT, text);
        lv_obj_set_width(range, 200);
        lv_obj_set_style_text_align(range, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(range, left + (width - 200) / 2, top + 212);
        snprintf(text, sizeof(text), "%02d:00", weather->hours[weather->hour_count - 1].hour);
        lv_obj_t *last = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_MUTED, text);
        lv_obj_set_width(last, 100);
        lv_obj_set_style_text_align(last, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(last, left + width - 100, top + 212);
    }

    const int days_top = top + 244, column = width / PANEL_WEATHER_DAYS;
    for (unsigned i = 0; i < weather->day_count; ++i) {
        const panel_wx_day_t *day = &weather->days[i];
        const int x = left + (int)i * column;
        lv_obj_t *name = ui_label_create(dialog, &lv_font_montserrat_16, i ? UI_COLOR_MUTED : UI_COLOR_TEXT,
                                         i ? day->name : "Today");
        lv_obj_set_width(name, column);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(name, x, days_top);
        lv_obj_t *day_icon = ui_weather_icon_create(dialog, 40, UI_COLOR_SURFACE);
        lv_obj_set_pos(day_icon, x + (column - 40) / 2, days_top + 26);
        ui_weather_icon_set(day_icon, day->condition);
        char high_text[8], low_text[8];
        ui_weather_format_temp(high_text, sizeof(high_text), day->high);
        ui_weather_format_temp(low_text, sizeof(low_text), day->low);
        snprintf(text, sizeof(text), "%s  %s", high_text, low_text);
        lv_obj_t *range = ui_label_create(dialog, &lv_font_montserrat_16, UI_COLOR_TEXT, text);
        lv_obj_set_width(range, column);
        lv_obj_set_style_text_align(range, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(range, x, days_top + 74);
        snprintf(text, sizeof(text), day->rain >= 0 ? "%d%%" : "", day->rain);
        lv_obj_t *chance = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_ACCENT, text);
        lv_obj_set_width(chance, column);
        lv_obj_set_style_text_align(chance, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(chance, x, days_top + 98);
    }

    lv_obj_t *close = ui_button_create(dialog, "Close", 110, 44);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, -20, 14);
    lv_obj_add_event_cb(close, close_popup, LV_EVENT_CLICKED, NULL);
}
