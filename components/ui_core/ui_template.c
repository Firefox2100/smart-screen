#include "ui_template.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "ota_service.h"
#include "ui_alerts.h"
#include "ui_device_info.h"
#include "ui_weather.h"
#include "ui_status.h"
#include "ui_theme.h"

/* Header geometry. The bar is BAR_HEIGHT tall; the notch hangs down to UI_HEADER_HEIGHT. */
#define BAR_HEIGHT 34
#define NOTCH_WIDTH 320
#define NOTCH_BOTTOM_RADIUS 18
#define NOTCH_FILLET_RADIUS 12
#define OUTLINE_WIDTH 2
/* Notch depth is UI_HEADER_HEIGHT - BAR_HEIGHT; fillet + bottom radii must not exceed it. */
_Static_assert(NOTCH_FILLET_RADIUS + NOTCH_BOTTOM_RADIUS < UI_HEADER_HEIGHT - BAR_HEIGHT, "notch radii too large");

#define MAX_PAGES 16 /* every templated screen, including detail pages */
#define MIN_VALID_YEAR 2024

typedef struct {
    lv_obj_t *wifi_icon;
    lv_obj_t *wifi_text;
    lv_obj_t *server_dot;
    lv_obj_t *server_text;
    lv_obj_t *time_label;
    lv_obj_t *date_label;
    lv_obj_t *update_dot; /* NULL where the button is not Settings */
    lv_obj_t *bell;
    lv_obj_t *badge;
    lv_obj_t *badge_count;
    lv_obj_t *weather;
} footer_widgets_t;

static footer_widgets_t footers[MAX_PAGES];
static unsigned footer_count;
static lv_timer_t *footer_timer;

/* ---- header ---------------------------------------------------------- */

static void draw_line(lv_layer_t *layer, lv_draw_line_dsc_t *dsc, int x1, int y1, int x2, int y2)
{
    dsc->p1.x = x1;
    dsc->p1.y = y1;
    dsc->p2.x = x2;
    dsc->p2.y = y2;
    lv_draw_line(layer, dsc);
}

static void draw_arc(lv_layer_t *layer, lv_draw_arc_dsc_t *dsc, int cx, int cy, int radius,
                     int start, int end)
{
    dsc->center.x = cx;
    dsc->center.y = cy;
    dsc->radius = radius;
    dsc->start_angle = start;
    dsc->end_angle = end;
    lv_draw_arc(layer, dsc);
}

/* Strokes the accent contour: bar edge, concave fillets, notch sides and rounded bottom. */
static void header_draw_outline(lv_event_t *event)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);

    const int left = area.x1;
    const int right = area.x2 + 1;
    const int middle = (left + right) / 2;
    const int x0 = middle - NOTCH_WIDTH / 2;
    const int x1 = middle + NOTCH_WIDTH / 2;
    const int rb = NOTCH_BOTTOM_RADIUS;
    const int rf = NOTCH_FILLET_RADIUS;
    /* The stroke path runs 1 px inside the filled shape's edge. Lines are centered on
     * the path; LVGL draws an arc's width inward from its radius, so arcs get the path
     * radius plus half the width. That keeps lines and arcs tangent (no kinks). */
    const int bar = area.y1 + BAR_HEIGHT;
    const int y = bar - 1;
    const int bottom = area.y1 + UI_HEADER_HEIGHT - 1;
    const int xl = x0 + 1;
    const int xr = x1 - 1;
    const int half = OUTLINE_WIDTH / 2;

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = UI_COLOR_ACCENT;
    line.width = OUTLINE_WIDTH;
    line.opa = LV_OPA_COVER;

    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.color = UI_COLOR_ACCENT;
    arc.width = OUTLINE_WIDTH;
    arc.opa = LV_OPA_COVER;

    draw_line(layer, &line, left, y, x0 - rf, y);
    draw_arc(layer, &arc, x0 - rf, bar + rf, rf + 1 + half, 270, 360);
    draw_line(layer, &line, xl, bar + rf, xl, bottom - rb);
    draw_arc(layer, &arc, x0 + rb, bottom - rb + 1, rb - 1 + half, 90, 180);
    draw_line(layer, &line, x0 + rb, bottom, x1 - rb, bottom);
    draw_arc(layer, &arc, x1 - rb, bottom - rb + 1, rb - 1 + half, 0, 90);
    draw_line(layer, &line, xr, bottom - rb, xr, bar + rf);
    draw_arc(layer, &arc, x1 + rf, bar + rf, rf + 1 + half, 180, 270);
    draw_line(layer, &line, x1 + rf, y, right, y);
}

static lv_obj_t *plain_obj(lv_obj_t *parent, lv_color_t color, int x, int y, int w, int h)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, color, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_clickable(obj, false);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

/* Concave fillet: a surface-colored square with a background-colored disc cut into its outer corner. */
static void create_fillet(lv_obj_t *parent, int x, int y, bool right_side)
{
    const int r = NOTCH_FILLET_RADIUS;
    lv_obj_t *square = plain_obj(parent, UI_COLOR_SURFACE, x, y, r, r);
    lv_obj_t *disc = plain_obj(square, UI_COLOR_BACKGROUND, right_side ? 0 : -r, 0, 2 * r, 2 * r);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
}

static void create_header(lv_obj_t *screen, const char *title)
{
    lv_obj_t *header = plain_obj(screen, UI_COLOR_BACKGROUND, 0, 0, UI_CONTENT_WIDTH, UI_HEADER_HEIGHT);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(header, header_draw_outline, LV_EVENT_DRAW_POST, NULL);

    const int x0 = (UI_CONTENT_WIDTH - NOTCH_WIDTH) / 2;
    plain_obj(header, UI_COLOR_SURFACE, 0, 0, UI_CONTENT_WIDTH, BAR_HEIGHT);

    /* Notch body starts above the bar so its top corners are hidden and clipped. */
    lv_obj_t *notch = plain_obj(header, UI_COLOR_SURFACE, x0, -NOTCH_BOTTOM_RADIUS, NOTCH_WIDTH,
                                UI_HEADER_HEIGHT + NOTCH_BOTTOM_RADIUS);
    lv_obj_set_style_radius(notch, NOTCH_BOTTOM_RADIUS, 0);

    create_fillet(header, x0 - NOTCH_FILLET_RADIUS, BAR_HEIGHT, false);
    create_fillet(header, x0 + NOTCH_WIDTH, BAR_HEIGHT, true);

    lv_obj_t *label = lv_label_create(header);
    lv_label_set_text(label, title);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(label, NOTCH_WIDTH - 2 * NOTCH_BOTTOM_RADIUS);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_TEXT, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, (UI_HEADER_HEIGHT - OUTLINE_WIDTH - 24) / 2 - 2);
}

/* ---- footer ---------------------------------------------------------- */

static void refresh_footers(lv_timer_t *timer)
{
    (void)timer;
    wifi_service_snapshot_t wifi;
    wifi_service_get_snapshot(&wifi);
    panel_mqtt_state_t mqtt = panel_mqtt_state();

    ui_level_t wifi_level, server_level;
    const char *wifi_text = ui_status_wifi(&wifi, &wifi_level);
    const char *server_text = ui_status_server(&mqtt, &server_level);

    char time_text[8] = "--:--";
    char date_text[24] = "Time not set";
    time_t now = time(NULL);
    struct tm local;
    if (localtime_r(&now, &local) && local.tm_year + 1900 >= MIN_VALID_YEAR) {
        strftime(time_text, sizeof(time_text), "%H:%M", &local);
        strftime(date_text, sizeof(date_text), "%a %d %b  %Z", &local);
    }

    ota_status_t ota;
    ota_service_get_status(&ota);
    const ui_alerts_summary_t *alerts = ui_alerts_poll();
    char count_text[8];
    snprintf(count_text, sizeof(count_text), alerts->count > 9 ? "9+" : "%u", alerts->count);
    const lv_color_t alert_color = alerts->worst == PANEL_ALERT_CRIT ? UI_COLOR_BAD :
                                   alerts->worst == PANEL_ALERT_WARN ? UI_COLOR_WARN : UI_COLOR_ACCENT;
    const panel_weather_t *weather = ui_weather_snapshot();
    for (unsigned i = 0; i < footer_count; ++i) {
        const footer_widgets_t *f = &footers[i];
        if (weather) ui_weather_badge_refresh(f->weather, weather, mqtt.connected && mqtt.gateway_online);
        if (f->update_dot) ui_hidden_set(f->update_dot, !ota.available[0]);
        ui_text_color_set(f->bell, alerts->count ? alert_color : UI_COLOR_MUTED);
        ui_hidden_set(f->badge, alerts->count == 0);
        if (alerts->count) {
            lv_obj_set_style_bg_color(f->badge, alert_color, 0);
            ui_label_set(f->badge_count, count_text);
        }
        lv_label_set_text(f->wifi_text, wifi_text);
        lv_obj_set_style_text_color(f->wifi_icon, ui_level_color(wifi_level), 0);
        lv_label_set_text(f->server_text, server_text);
        lv_obj_set_style_bg_color(f->server_dot, ui_level_color(server_level), 0);
        lv_label_set_text(f->time_label, time_text);
        lv_label_set_text(f->date_label, date_text);
    }
}

static lv_obj_t *create_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    return label;
}

static void open_device_info(lv_event_t *event)
{
    (void)event;
    ui_device_info_open();
}

static void open_alerts(lv_event_t *event)
{
    (void)event;
    ui_alerts_open();
}

static void create_footer(lv_obj_t *screen, const ui_page_config_t *config)
{
    lv_obj_t *footer = plain_obj(screen, UI_COLOR_SURFACE, 0, 600 - UI_FOOTER_HEIGHT,
                                 UI_CONTENT_WIDTH, UI_FOOTER_HEIGHT);
    lv_obj_set_style_border_width(footer, 2, 0);
    lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(footer, UI_COLOR_BORDER, 0);

    /* Tapping the connectivity area (left of the footer) opens the device info popup. */
    lv_obj_t *status_area = plain_obj(footer, UI_COLOR_SURFACE_ALT, 0, 2, 420, UI_FOOTER_HEIGHT - 2);
    lv_obj_set_style_bg_opa(status_area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(status_area, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_clickable(status_area, true);
    lv_obj_add_event_cb(status_area, open_device_info, LV_EVENT_CLICKED, NULL);

    footer_widgets_t *f = footer_count < MAX_PAGES ? &footers[footer_count] : NULL;
    lv_obj_t *wifi_icon = create_label(footer, &lv_font_montserrat_24, UI_COLOR_MUTED);
    lv_label_set_text(wifi_icon, LV_SYMBOL_WIFI);
    lv_obj_align(wifi_icon, LV_ALIGN_LEFT_MID, 28, 0);

    lv_obj_t *wifi_text = create_label(footer, &lv_font_montserrat_16, UI_COLOR_TEXT);
    lv_label_set_long_mode(wifi_text, LV_LABEL_LONG_DOT);
    lv_obj_set_width(wifi_text, 300);
    lv_obj_align(wifi_text, LV_ALIGN_LEFT_MID, 72, -13);

    lv_obj_t *server_dot = plain_obj(footer, UI_COLOR_MUTED, 74, 0, 10, 10);
    lv_obj_set_style_radius(server_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(server_dot, LV_ALIGN_LEFT_MID, 74, 14);

    lv_obj_t *server_text = create_label(footer, &lv_font_montserrat_14, UI_COLOR_MUTED);
    lv_label_set_long_mode(server_text, LV_LABEL_LONG_DOT);
    lv_obj_set_width(server_text, 280);
    lv_obj_align(server_text, LV_ALIGN_LEFT_MID, 92, 14);

    lv_obj_t *action = ui_button_create(footer, config->action_symbol, 96, 56);
    /* A dot on the Settings button says an update is waiting there. */
    lv_obj_t *update_dot = NULL;
    if (!strcmp(config->action_symbol, LV_SYMBOL_SETTINGS)) {
        update_dot = plain_obj(action, UI_COLOR_WARN, 0, 0, 12, 12);
        lv_obj_set_style_radius(update_dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_align(update_dot, LV_ALIGN_TOP_RIGHT, 0, 0);
        ui_hidden_set(update_dot, true);
    }
    lv_obj_set_style_radius(action, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(action, UI_COLOR_ACCENT, 0);
    lv_obj_align(action, LV_ALIGN_CENTER, 0, 0);
    if (config->action_cb) {
        lv_obj_add_event_cb(action, config->action_cb, LV_EVENT_CLICKED, config->action_user_data);
    }

    /* The alert bell sits just left of the date and clock; a badge shows how many alerts are active. */
    lv_obj_t *bell_area = plain_obj(footer, UI_COLOR_SURFACE_ALT, 756, 2, 84, UI_FOOTER_HEIGHT - 2);
    lv_obj_set_style_bg_opa(bell_area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(bell_area, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_clickable(bell_area, true);
    lv_obj_add_event_cb(bell_area, open_alerts, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bell = create_label(bell_area, &lv_font_montserrat_24, UI_COLOR_MUTED);
    lv_label_set_text(bell, LV_SYMBOL_BELL);
    lv_obj_align(bell, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *badge = plain_obj(bell_area, UI_COLOR_BAD, 0, 0, 24, 24);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(badge, LV_ALIGN_CENTER, 18, -14);
    lv_obj_t *badge_count = create_label(badge, &lv_font_montserrat_14, UI_COLOR_BACKGROUND);
    lv_label_set_text(badge_count, "0");
    lv_obj_center(badge_count);
    ui_hidden_set(badge, true);

    lv_obj_t *weather_badge = ui_weather_badge_create(footer, 600, 130, UI_FOOTER_HEIGHT - 2);

    lv_obj_t *time_label = create_label(footer, &lv_font_montserrat_24, UI_COLOR_TEXT);
    lv_obj_set_style_text_align(time_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(time_label, 220);
    lv_obj_align(time_label, LV_ALIGN_RIGHT_MID, -28, -12);

    lv_obj_t *date_label = create_label(footer, &lv_font_montserrat_14, UI_COLOR_MUTED);
    lv_obj_set_style_text_align(date_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(date_label, 220);
    lv_obj_align(date_label, LV_ALIGN_RIGHT_MID, -28, 16);

    if (f) {
        *f = (footer_widgets_t){wifi_icon, wifi_text, server_dot, server_text, time_label, date_label,
                               update_dot, bell, badge, badge_count, weather_badge};
        footer_count++;
    } else {
        ESP_LOGE("ui_template", "footer table full (%d): this page's footer will not update", MAX_PAGES);
    }
}

/* ---- side tabs --------------------------------------------------------- */

#define TAB_HEIGHT 132
#define TAB_RADIUS 26 /* inner corners; the outer half hangs off-screen so only the inner side is rounded */

/* Outlines the cut edge, but only where it passes through a card: the outline is clipped to
 * each content child's bounds, so it continues the card border into the notch and ends at the
 * card's edge instead of wrapping around the tab through the gaps. */
static void moat_draw_outline(lv_event_t *event)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_obj_t *content = lv_event_get_user_data(event);
    lv_area_t moat;
    lv_obj_get_coords(lv_event_get_target_obj(event), &moat);

    lv_draw_border_dsc_t border;
    lv_draw_border_dsc_init(&border);
    border.color = UI_COLOR_BORDER;
    border.width = 1;
    border.opa = LV_OPA_COVER;
    border.side = LV_BORDER_SIDE_FULL;
    border.radius = TAB_RADIUS + UI_SIDE_TAB_GAP;

    const lv_area_t saved = layer->_clip_area;
    for (uint32_t i = 0; i < lv_obj_get_child_count(content); ++i) {
        lv_area_t clip;
        lv_obj_get_coords(lv_obj_get_child(content, i), &clip);
        clip.x1 = LV_MAX(clip.x1, saved.x1);
        clip.y1 = LV_MAX(clip.y1, saved.y1);
        clip.x2 = LV_MIN(clip.x2, saved.x2);
        clip.y2 = LV_MIN(clip.y2, saved.y2);
        if (clip.x1 <= clip.x2 && clip.y1 <= clip.y2) {
            layer->_clip_area = clip;
            lv_draw_border(layer, &border, &moat);
        }
    }
    layer->_clip_area = saved;
}

static void create_tab(lv_obj_t *screen, lv_obj_t *content, const ui_tab_config_t *tab, bool right)
{
    /* Moat: a background-colored rounded slab drawn over the cards, concentric with the tab,
     * so cards under it look notched around the tab (like the header notch around the title). */
    const int tab_y = UI_HEADER_HEIGHT + (UI_CONTENT_HEIGHT - TAB_HEIGHT) / 2;
    const int moat_overhang = TAB_RADIUS + UI_SIDE_TAB_GAP + 4;
    const int moat_w = UI_SIDE_TAB_WIDTH + UI_SIDE_TAB_GAP + moat_overhang;
    lv_obj_t *moat = plain_obj(screen, UI_COLOR_BACKGROUND,
                               right ? UI_CONTENT_WIDTH - UI_SIDE_TAB_WIDTH - UI_SIDE_TAB_GAP : -moat_overhang,
                               tab_y - UI_SIDE_TAB_GAP, moat_w, TAB_HEIGHT + 2 * UI_SIDE_TAB_GAP);
    lv_obj_set_style_radius(moat, TAB_RADIUS + UI_SIDE_TAB_GAP, 0);
    lv_obj_add_event_cb(moat, moat_draw_outline, LV_EVENT_DRAW_POST, content);

    lv_obj_t *button = lv_button_create(screen);
    lv_obj_set_size(button, UI_SIDE_TAB_WIDTH + TAB_RADIUS, TAB_HEIGHT);
    lv_obj_set_pos(button, right ? UI_CONTENT_WIDTH - UI_SIDE_TAB_WIDTH : -TAB_RADIUS,
                   tab_y);
    lv_obj_set_style_radius(button, TAB_RADIUS, 0);
    lv_obj_set_style_bg_color(button, UI_COLOR_ACCENT_SURFACE, 0);
    lv_obj_set_style_bg_color(button, UI_COLOR_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_ext_click_area(button, 8);
    if (tab->cb) {
        lv_obj_add_event_cb(button, tab->cb, LV_EVENT_CLICKED, tab->user_data);
    }

    lv_obj_t *icon = ui_icon_create(button, tab->icon, 28, UI_COLOR_ON_ACCENT_SURFACE, UI_COLOR_ACCENT_SURFACE);
    lv_obj_set_style_text_color(icon, UI_COLOR_ON_ACCENT_SURFACE, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, right ? (UI_SIDE_TAB_WIDTH - 28) / 2 : TAB_RADIUS + (UI_SIDE_TAB_WIDTH - 28) / 2, 0);
}

/* ---- page ------------------------------------------------------------ */

ui_page_t ui_template_create(const ui_page_config_t *config)
{
    ui_page_t page = {0};
    page.screen = lv_obj_create(NULL);
    ui_style_screen(page.screen);
    lv_obj_set_scrollable(page.screen, false);

    page.content = plain_obj(page.screen, UI_COLOR_BACKGROUND, 0, UI_HEADER_HEIGHT,
                             UI_CONTENT_WIDTH, UI_CONTENT_HEIGHT);
    lv_obj_set_style_bg_opa(page.content, LV_OPA_TRANSP, 0);

    create_header(page.screen, config->title);
    create_footer(page.screen, config);
    if (config->left_tab.icon != UI_ICON_NONE) {
        create_tab(page.screen, page.content, &config->left_tab, false);
    }
    if (config->right_tab.icon != UI_ICON_NONE) {
        create_tab(page.screen, page.content, &config->right_tab, true);
    }

    if (!footer_timer) {
        footer_timer = lv_timer_create(refresh_footers, 1000, NULL);
    }
    refresh_footers(NULL);
    return page;
}
