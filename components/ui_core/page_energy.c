/*
 * Energy page: electricity and gas side by side. Each card shows today's and yesterday's use
 * and estimated cost, plus a 14-day bar chart. Tap a card to switch the chart between kWh and
 * estimated cost. The numbers come from the gateway's panel/v1/state/energy summary.
 */
#include "ui_pages.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panel_mqtt.h"
#include "ui_nav.h"
#include "ui_template.h"
#include "ui_theme.h"

#define CARD_GAP 14
#define CARD_TOP 14
#define CHART_TOP 160
#define CHART_HEIGHT 190

typedef struct {
    lv_obj_t *status;
    lv_obj_t *today_value;
    lv_obj_t *today_cost;
    lv_obj_t *yesterday_value;
    lv_obj_t *yesterday_cost;
    lv_obj_t *chart;
    lv_obj_t *unit;     /* "kWh" or "GBP (estimated)", inside the chart */
    lv_obj_t *empty;    /* "Collecting history" */
    lv_obj_t *rates;
    lv_chart_series_t *series;
    uint32_t drawn;     /* signature of what the chart shows, to redraw only on change */
} fuel_card_t;

static fuel_card_t cards[2]; /* electricity, gas */
static bool show_cost;

static void toggle_unit(lv_event_t *event)
{
    (void)event;
    show_cost = !show_cost;
    for (unsigned i = 0; i < 2; ++i) cards[i].drawn = 0;
}

static void format_use(char *out, size_t size, float kwh)
{
    if (isnan(kwh)) snprintf(out, size, "--");
    else snprintf(out, size, "%.1f kWh", (double)kwh);
}

static void format_cost(char *out, size_t size, float cost)
{
    if (isnan(cost)) snprintf(out, size, "--");
    else snprintf(out, size, "GBP %.2f", (double)cost); /* the built-in fonts have no pound sign */
}

static void status_text(const panel_energy_t *energy, bool connected, char *out, size_t size,
                        lv_color_t *color)
{
    const bool stale = panel_mqtt_energy_is_stale(energy, connected);
    *color = stale ? UI_COLOR_WARN : UI_COLOR_OK;
    if (energy->status == PANEL_DEVICE_UNKNOWN) {
        snprintf(out, size, "Waiting for data");
        *color = UI_COLOR_MUTED;
    } else if (!connected) {
        snprintf(out, size, "Broker offline - stale");
    } else if (energy->status == PANEL_DEVICE_OFFLINE) {
        snprintf(out, size, "Home Assistant unreachable");
        *color = UI_COLOR_BAD;
    } else if (stale) {
        const int32_t age = panel_mqtt_energy_age_seconds(energy);
        if (age >= 0) snprintf(out, size, "Stale - updated %d min ago", (int)(age / 60));
        else snprintf(out, size, "Stale");
    } else {
        snprintf(out, size, "%s", energy->tariff[0] ? energy->tariff : "Online");
    }
}

static uint32_t signature(const panel_fuel_t *fuel)
{
    uint32_t hash = 2166136261u ^ (show_cost ? 1u : 0u);
    const float *series[2] = {fuel->kwh, fuel->cost};
    for (unsigned s = 0; s < 2; ++s) {
        for (unsigned i = 0; i < PANEL_ENERGY_DAYS; ++i) {
            uint32_t bits;
            memcpy(&bits, &series[s][i], sizeof(bits));
            hash = (hash ^ bits) * 16777619u;
        }
    }
    return hash | 2u; /* never 0, which means "not drawn" */
}

static void draw_chart(fuel_card_t *card, const panel_fuel_t *fuel, lv_color_t color)
{
    const uint32_t sig = signature(fuel);
    if (card->drawn == sig) return;
    card->drawn = sig;
    const float *values = show_cost ? fuel->cost : fuel->kwh;
    const float scale = show_cost ? 100.0f : 10.0f; /* whole pence, or tenths of a kWh */
    float peak = 0;
    unsigned known = 0;
    for (unsigned i = 0; i < PANEL_ENERGY_DAYS; ++i) {
        if (isnan(values[i])) continue;
        known++;
        if (values[i] > peak) peak = values[i];
    }
    int32_t top = (int32_t)ceilf(peak * scale * 1.15f);
    if (top < 10) top = 10;
    lv_chart_set_axis_range(card->chart, LV_CHART_AXIS_PRIMARY_Y, 0, top);
    lv_chart_set_series_color(card->chart, card->series, color);
    for (unsigned i = 0; i < PANEL_ENERGY_DAYS; ++i) {
        lv_chart_set_series_value_by_id(card->chart, card->series, i,
                                        isnan(values[i]) ? LV_CHART_POINT_NONE
                                                         : (int32_t)lroundf(values[i] * scale));
    }
    lv_chart_refresh(card->chart);
    ui_label_set(card->unit, show_cost ? "GBP, estimated" : "kWh per day");
    ui_hidden_set(card->empty, known >= 2);
}

static void render_card(fuel_card_t *card, const panel_fuel_t *fuel, bool fresh, lv_color_t color)
{
    char text[40];
    const float today_kwh = fuel->kwh[PANEL_ENERGY_DAYS - 1];
    const float yesterday_kwh = fuel->kwh[PANEL_ENERGY_DAYS - 2];
    format_use(text, sizeof(text), today_kwh);
    ui_label_set(card->today_value, text);
    format_cost(text, sizeof(text), fuel->cost[PANEL_ENERGY_DAYS - 1]);
    ui_label_set(card->today_cost, text);
    format_use(text, sizeof(text), yesterday_kwh);
    ui_label_set(card->yesterday_value, text);
    format_cost(text, sizeof(text), fuel->cost[PANEL_ENERGY_DAYS - 2]);
    ui_label_set(card->yesterday_cost, text);
    const lv_color_t value_color = fresh ? UI_COLOR_TEXT : UI_COLOR_MUTED;
    ui_text_color_set(card->today_value, value_color);
    ui_text_color_set(card->yesterday_value, value_color);

    if (fuel->rates_available) {
        snprintf(text, sizeof(text), "%.2fp per kWh  |  %.2fp a day standing",
                 (double)fuel->rate_pence, (double)fuel->standing_pence);
    } else {
        snprintf(text, sizeof(text), "Rates unavailable");
    }
    ui_label_set(card->rates, text);
    draw_chart(card, fuel, fresh ? color : UI_COLOR_MUTED);
}

static void refresh_energy(lv_timer_t *timer)
{
    (void)timer;
    panel_energy_t energy;
    panel_mqtt_get_energy(&energy);
    const bool connected = panel_mqtt_state().connected;
    const bool fresh = !panel_mqtt_energy_is_stale(&energy, connected);
    char status[40];
    lv_color_t status_color;
    status_text(&energy, connected, status, sizeof(status), &status_color);
    for (unsigned i = 0; i < 2; ++i) {
        ui_label_set(cards[i].status, status);
        ui_text_color_set(cards[i].status, status_color);
    }
    render_card(&cards[0], &energy.electricity, fresh, UI_COLOR_ACCENT);
    render_card(&cards[1], &energy.gas, fresh, UI_COLOR_HEAT);
}

static void build_card(lv_obj_t *content, fuel_card_t *card, const char *title, lv_color_t color,
                       int x, int width, int left_pad, int right_pad)
{
    lv_obj_t *root = ui_card_create(content);
    lv_obj_set_pos(root, x, CARD_TOP);
    lv_obj_set_size(root, width, UI_CONTENT_HEIGHT - 2 * CARD_TOP);
    lv_obj_set_clickable(root, true);
    lv_obj_add_event_cb(root, toggle_unit, LV_EVENT_CLICKED, NULL);

    const int left = 24 + left_pad;
    const int inner = width - left - 24 - right_pad;
    lv_obj_t *dot = lv_obj_create(root);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 12, 12);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(dot, color, 0);
    lv_obj_set_clickable(dot, false);
    lv_obj_set_pos(dot, left, 24);
    lv_obj_t *name = ui_label_create(root, &lv_font_montserrat_20, UI_COLOR_TEXT, title);
    lv_obj_set_pos(name, left + 22, 18);
    card->status = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "Waiting for data");
    lv_obj_set_width(card->status, inner / 2);
    lv_label_set_long_mode(card->status, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(card->status, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(card->status, left + inner - inner / 2, 22);

    const int second = left + inner / 2 + 10;
    lv_obj_t *caption = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "Today");
    lv_obj_set_pos(caption, left, 58);
    card->today_value = ui_label_create(root, &lv_font_montserrat_32, UI_COLOR_TEXT, "--");
    lv_obj_set_pos(card->today_value, left, 76);
    card->today_cost = ui_label_create(root, &lv_font_montserrat_20, color, "--");
    lv_obj_set_pos(card->today_cost, left, 120);

    caption = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "Yesterday");
    lv_obj_set_pos(caption, second, 58);
    card->yesterday_value = ui_label_create(root, &lv_font_montserrat_24, UI_COLOR_TEXT, "--");
    lv_obj_set_pos(card->yesterday_value, second, 80);
    card->yesterday_cost = ui_label_create(root, &lv_font_montserrat_16, UI_COLOR_MUTED, "--");
    lv_obj_set_pos(card->yesterday_cost, second, 120);

    card->chart = lv_chart_create(root);
    lv_obj_set_size(card->chart, inner, CHART_HEIGHT);
    lv_obj_set_pos(card->chart, left, CHART_TOP);
    lv_obj_set_clickable(card->chart, false);
    lv_chart_set_type(card->chart, LV_CHART_TYPE_BAR);
    lv_chart_set_point_count(card->chart, PANEL_ENERGY_DAYS);
    lv_chart_set_div_line_count(card->chart, 3, 0);
    lv_obj_set_style_bg_color(card->chart, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(card->chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card->chart, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(card->chart, 1, 0);
    lv_obj_set_style_radius(card->chart, 8, 0);
    lv_obj_set_style_pad_all(card->chart, 10, 0);
    lv_obj_set_style_pad_column(card->chart, 4, 0);
    lv_obj_set_style_line_color(card->chart, UI_COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_line_width(card->chart, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(card->chart, 3, LV_PART_ITEMS);
    card->series = lv_chart_add_series(card->chart, color, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(card->chart, card->series, LV_CHART_POINT_NONE);
    card->unit = ui_label_create(card->chart, &lv_font_montserrat_14, UI_COLOR_MUTED, "kWh per day");
    lv_obj_align(card->unit, LV_ALIGN_TOP_LEFT, 0, -4);
    card->empty = ui_label_create(card->chart, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                  "Collecting history");
    lv_obj_center(card->empty);

    lv_obj_t *older = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "14 days ago");
    lv_obj_set_pos(older, left, CHART_TOP + CHART_HEIGHT + 6);
    lv_obj_t *now = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "Today");
    lv_obj_set_width(now, 100);
    lv_obj_set_style_text_align(now, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(now, left + inner - 100, CHART_TOP + CHART_HEIGHT + 6);
    card->rates = ui_label_create(root, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_set_width(card->rates, inner);
    lv_label_set_long_mode(card->rates, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(card->rates, left, CHART_TOP + CHART_HEIGHT + 38);
}

void page_energy_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Energy",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_DEVICES, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_DEVICES},
        .right_tab = {UI_ICON_TODO, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_TODO},
    });
    ui_nav_register(UI_SCREEN_ENERGY, page.screen, UI_SCREEN_DEVICES, UI_NAV_AXIS_HORIZONTAL);

    /* Both cards run to the margin and are notched around their tab, which is on the outer edge. */
    const int width = (UI_CONTENT_WIDTH - 2 * UI_PAGE_MARGIN - CARD_GAP) / 2;
    build_card(page.content, &cards[0], "Electricity", UI_COLOR_ACCENT, UI_PAGE_MARGIN, width, UI_TAB_PAD, 0);
    build_card(page.content, &cards[1], "Gas", UI_COLOR_HEAT, UI_PAGE_MARGIN + width + CARD_GAP, width,
               0, UI_TAB_PAD);
    refresh_energy(NULL);
    lv_timer_create(refresh_energy, 2000, NULL);
}
