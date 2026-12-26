/*
 * Devices page: one tile per monitored device, grouped in three columns, plus a detail
 * page. Every device arrives as the same bounded summary (status, gauges, facts; see
 * panel_mqtt.h), so tiles and details are rendered by the same code from a
 * panel_device_t. Adding a device means adding a gateway summary and one table entry here.
 */
#include "ui_pages.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panel_mqtt.h"
#include "ui_nav.h"
#include "ui_template.h"
#include "ui_theme.h"

#define GROUP_COUNT 3
#define GROUP_TOP 14
#define GROUP_GAP 14
#define GROUP_TITLE_HEIGHT 58
#define GROUP_BOTTOM_PAD 10
#define TILE_GAP 10
#define SLOT_TOP 52   /* first gauge/fact line inside a tile */
#define SLOT_PITCH 19
#define SLOT_BOTTOM_PAD 4
#define MAX_SLOTS 6
#define FACT_LABEL_WIDTH 110
#define GAUGE_LABEL_WIDTH 54 /* fits "VRAM" at 16 pt */
#define GAUGE_VALUE_WIDTH 46
#define DETAIL_TOP 100         /* first metric panel / fact row, below the title */
#define DETAIL_BOTTOM 410
#define DETAIL_RING 96         /* ring gauge diameter, also the chart height */
#define DETAIL_PANEL_PITCH 104
#define DETAIL_FACT_PITCH 36
#define DETAIL_FACT_WIDTH 290
#define DETAIL_FACT_LABEL_WIDTH 110

typedef enum { SEV_UNKNOWN, SEV_OK, SEV_WARN, SEV_BAD } severity_t;

typedef struct {
    lv_obj_t *label;
    lv_obj_t *bar;
    lv_obj_t *value;
    int x;
    int width;
    int fact_mode; /* -1 until first rendered, then 0 gauge / 1 fact */
} slot_t;

typedef struct {
    lv_obj_t *dot;
    lv_obj_t *status;
    slot_t slots[MAX_SLOTS];
    unsigned slot_count;
} tile_t;

typedef struct {
    lv_obj_t *label;
    lv_obj_t *value;
} fact_cell_t;

/* One metric on the detail page: a ring gauge beside a history line chart. */
typedef struct {
    lv_obj_t *arc;
    lv_obj_t *name;
    lv_obj_t *value;
    lv_obj_t *chart;
    lv_obj_t *empty; /* "No history yet" over the chart */
    lv_chart_series_t *series;
    int drawn_device;       /* what the chart currently shows, to redraw only on change */
    uint32_t drawn_revision;
    uint32_t drawn_color;
} metric_panel_t;

typedef struct {
    const char *name;
    const panel_device_id_t *devices;
    unsigned count;
} group_t;

static const char *const device_names[PANEL_DEVICE_COUNT] = {
    [PANEL_DEVICE_HOME_SERVER] = "Home Server",
    [PANEL_DEVICE_AI_PC] = "AI PC",
    [PANEL_DEVICE_NAS] = "Synology NAS",
    [PANEL_DEVICE_UPS] = "UPS",
    [PANEL_DEVICE_ASA] = "Cisco ASA",
    [PANEL_DEVICE_PIHOLE] = "Pi-hole / RPi",
    [PANEL_DEVICE_ROUTER] = "ASUS Router",
    [PANEL_DEVICE_PRINTER] = "3D Printer",
};
static const panel_device_id_t compute_devices[] = {PANEL_DEVICE_HOME_SERVER, PANEL_DEVICE_AI_PC,
                                                    PANEL_DEVICE_PRINTER};
static const panel_device_id_t network_devices[] = {PANEL_DEVICE_PIHOLE, PANEL_DEVICE_ROUTER,
                                                    PANEL_DEVICE_ASA};
static const panel_device_id_t storage_devices[] = {PANEL_DEVICE_NAS, PANEL_DEVICE_UPS};
static const group_t groups[GROUP_COUNT] = {
    {"Compute & Print", compute_devices, sizeof(compute_devices) / sizeof(compute_devices[0])},
    {"Network", network_devices, sizeof(network_devices) / sizeof(network_devices[0])},
    {"Storage & Power", storage_devices, sizeof(storage_devices) / sizeof(storage_devices[0])},
};

static tile_t tiles[PANEL_DEVICE_COUNT];
static panel_device_id_t selected_device = PANEL_DEVICE_HOME_SERVER;
static lv_obj_t *detail_name;
static lv_obj_t *detail_status;
static metric_panel_t detail_panels[PANEL_GAUGE_MAX];
static fact_cell_t detail_facts[PANEL_FACT_MAX];
static lv_obj_t *detail_caption;
static lv_obj_t *detail_camera_button; /* only for devices that have a camera */

/* ---- widget helpers: every setter skips unchanged values so a quiet second repaints nothing */

static void set_bg_color(lv_obj_t *object, lv_color_t color, lv_style_selector_t part)
{
    if (lv_color_to_u32(lv_obj_get_style_bg_color(object, part)) != lv_color_to_u32(color)) {
        lv_obj_set_style_bg_color(object, color, part);
    }
}

static slot_t create_slot(lv_obj_t *parent, const lv_font_t *font, int x, int y, int width)
{
    slot_t slot = {.x = x, .width = width, .fact_mode = -1};
    slot.label = ui_label_create(parent, font, UI_COLOR_MUTED, "");
    lv_label_set_long_mode(slot.label, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(slot.label, x, y);

    slot.bar = lv_bar_create(parent);
    lv_obj_set_size(slot.bar, width - GAUGE_LABEL_WIDTH - GAUGE_VALUE_WIDTH - 8, 10);
    lv_obj_set_pos(slot.bar, x + GAUGE_LABEL_WIDTH + 4, y + 4);
    lv_bar_set_range(slot.bar, 0, 100);
    lv_obj_set_style_radius(slot.bar, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(slot.bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slot.bar, UI_COLOR_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slot.bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slot.bar, UI_COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slot.bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_clickable(slot.bar, false);

    slot.value = ui_label_create(parent, font, UI_COLOR_TEXT, "");
    lv_obj_set_style_text_align(slot.value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(slot.value, x, y);
    ui_hidden_set(slot.label, true);
    ui_hidden_set(slot.bar, true);
    ui_hidden_set(slot.value, true);
    return slot;
}

static void slot_set_mode(slot_t *slot, bool fact)
{
    if (slot->fact_mode == (int)fact) return;
    slot->fact_mode = fact;
    if (fact) {
        lv_obj_set_width(slot->label, FACT_LABEL_WIDTH);
        lv_obj_set_x(slot->value, slot->x + FACT_LABEL_WIDTH);
        lv_obj_set_width(slot->value, slot->width - FACT_LABEL_WIDTH);
    } else {
        lv_obj_set_width(slot->label, GAUGE_LABEL_WIDTH);
        lv_obj_set_x(slot->value, slot->x + slot->width - GAUGE_VALUE_WIDTH);
        lv_obj_set_width(slot->value, GAUGE_VALUE_WIDTH);
    }
}

static void slot_clear(slot_t *slot)
{
    ui_hidden_set(slot->label, true);
    ui_hidden_set(slot->bar, true);
    ui_hidden_set(slot->value, true);
}

/* ---- status model: how a device summary reads on screen */

static severity_t from_level(panel_level_t level)
{
    return level == PANEL_LEVEL_BAD ? SEV_BAD : level == PANEL_LEVEL_WARN ? SEV_WARN : SEV_OK;
}

static severity_t worse(severity_t a, severity_t b)
{
    return a > b ? a : b;
}

static severity_t gauge_severity(const panel_gauge_t *gauge)
{
    if (!gauge->available || gauge->neutral) return SEV_OK;
    if (gauge->invert) {
        return gauge->percent <= gauge->bad ? SEV_BAD : gauge->percent <= gauge->warn ? SEV_WARN : SEV_OK;
    }
    return gauge->percent >= gauge->bad ? SEV_BAD : gauge->percent >= gauge->warn ? SEV_WARN : SEV_OK;
}

static bool device_fresh(const panel_device_t *device, bool broker_connected)
{
    return device->status == PANEL_DEVICE_ONLINE &&
           !panel_mqtt_device_is_stale(device, broker_connected);
}

static severity_t device_severity(const panel_device_t *device, bool broker_connected)
{
    if (device->status == PANEL_DEVICE_UNKNOWN) return SEV_UNKNOWN;
    if (device->status == PANEL_DEVICE_OFFLINE) return SEV_BAD;
    if (!device_fresh(device, broker_connected)) return SEV_WARN;
    if (device->level == PANEL_LEVEL_IDLE) return SEV_UNKNOWN; /* switched off on purpose: grey */
    severity_t result = from_level(device->level);
    for (unsigned i = 0; i < device->gauge_count; ++i) {
        result = worse(result, gauge_severity(&device->gauges[i]));
    }
    return result;
}

static lv_color_t severity_color(severity_t severity)
{
    switch (severity) {
    case SEV_OK: return UI_COLOR_OK;
    case SEV_WARN: return UI_COLOR_WARN;
    case SEV_BAD: return UI_COLOR_BAD;
    default: return UI_COLOR_MUTED;
    }
}

static void format_age(int32_t seconds, char *out, size_t size)
{
    if (seconds < 0) out[0] = '\0';
    else if (seconds < 3600) snprintf(out, size, "%d min", (int)(seconds / 60));
    else if (seconds < 86400) snprintf(out, size, "%d h", (int)(seconds / 3600));
    else snprintf(out, size, "%d d", (int)(seconds / 86400));
}

static void status_text(const panel_device_t *device, bool broker_connected, char *out, size_t size)
{
    if (device->status == PANEL_DEVICE_UNKNOWN) {
        snprintf(out, size, "Waiting for data");
    } else if (!broker_connected) {
        snprintf(out, size, "Broker offline - stale");
    } else if (device->status == PANEL_DEVICE_OFFLINE) {
        snprintf(out, size, "Offline");
    } else if (!device_fresh(device, broker_connected)) {
        char age[16];
        format_age(panel_mqtt_device_age_seconds(device), age, sizeof(age));
        if (age[0]) snprintf(out, size, "Stale - updated %s ago", age);
        else snprintf(out, size, "Stale");
    } else if (device->headline[0]) {
        snprintf(out, size, "%s", device->headline);
    } else {
        const panel_gauge_t *worst = NULL;
        severity_t worst_severity = SEV_OK;
        for (unsigned i = 0; i < device->gauge_count; ++i) {
            severity_t severity = gauge_severity(&device->gauges[i]);
            if (severity > worst_severity) {
                worst_severity = severity;
                worst = &device->gauges[i];
            }
        }
        if (worst) snprintf(out, size, "Online - %s %s", worst->label, worst->invert ? "low" : "high");
        else snprintf(out, size, "Online");
    }
}

/* ---- rendering shared by tiles and the detail page */

static lv_color_t gauge_color(const panel_gauge_t *gauge, bool fresh)
{
    if (!fresh || !gauge->available) return UI_COLOR_MUTED;
    const severity_t severity = gauge_severity(gauge);
    return severity == SEV_OK ? UI_COLOR_ACCENT : severity_color(severity);
}

static void render_gauge(slot_t *slot, const panel_gauge_t *gauge, bool fresh)
{
    char value[12];
    slot_set_mode(slot, false);
    const bool shown = gauge->available;
    lv_color_t color = gauge_color(gauge, fresh);
    if (shown) snprintf(value, sizeof(value), "%.0f%%", gauge->percent);
    else snprintf(value, sizeof(value), "--");
    ui_label_set(slot->label, gauge->label);
    ui_label_set(slot->value, value);
    ui_text_color_set(slot->value, color);
    set_bg_color(slot->bar, color, LV_PART_INDICATOR);
    const int percent = shown ? (int)(gauge->percent + 0.5f) : 0;
    if (lv_bar_get_value(slot->bar) != percent) lv_bar_set_value(slot->bar, percent, LV_ANIM_OFF);
    ui_hidden_set(slot->label, false);
    ui_hidden_set(slot->bar, false);
    ui_hidden_set(slot->value, false);
}

static void render_fact(slot_t *slot, const panel_fact_t *fact, bool fresh)
{
    slot_set_mode(slot, true);
    ui_label_set(slot->label, fact->label);
    ui_label_set(slot->value, fact->value);
    ui_text_color_set(slot->value, fresh ? UI_COLOR_TEXT : UI_COLOR_MUTED);
    ui_hidden_set(slot->label, false);
    ui_hidden_set(slot->bar, true);
    ui_hidden_set(slot->value, false);
}

/* Gauges first, then facts, in however many lines the tile has. */
static void render_tile(tile_t *tile, const panel_device_t *device, bool broker_connected)
{
    const severity_t severity = device_severity(device, broker_connected);
    const bool fresh = device_fresh(device, broker_connected);
    char status[48];
    status_text(device, broker_connected, status, sizeof(status));
    ui_label_set(tile->status, status);
    ui_text_color_set(tile->status, severity_color(severity));
    set_bg_color(tile->dot, severity_color(severity), LV_PART_MAIN);

    unsigned slot = 0;
    for (unsigned i = 0; i < device->gauge_count && slot < tile->slot_count; ++i, ++slot) {
        render_gauge(&tile->slots[slot], &device->gauges[i], fresh);
    }
    for (unsigned i = 0; i < device->fact_count && slot < tile->slot_count; ++i, ++slot) {
        render_fact(&tile->slots[slot], &device->facts[i], fresh);
    }
    for (; slot < tile->slot_count; ++slot) slot_clear(&tile->slots[slot]);
}

static void draw_history(metric_panel_t *panel, panel_device_id_t device,
                         const panel_history_t *history, const panel_gauge_t *gauge,
                         lv_color_t color)
{
    const uint32_t color_value = lv_color_to_u32(color);
    if (panel->drawn_device == (int)device && panel->drawn_revision == history->revision &&
        panel->drawn_color == color_value) {
        return;
    }
    panel->drawn_device = (int)device;
    panel->drawn_revision = history->revision;
    panel->drawn_color = color_value;
    lv_chart_set_series_color(panel->chart, panel->series, color);
    const panel_series_t *match = NULL;
    for (unsigned i = 0; i < history->series_count; ++i) {
        if (!strcmp(history->series[i].label, gauge->label)) match = &history->series[i];
    }
    unsigned valid = 0;
    for (unsigned i = 0; i < PANEL_HISTORY_POINTS; ++i) {
        const uint8_t point = match ? match->points[i] : PANEL_HISTORY_NONE;
        valid += point != PANEL_HISTORY_NONE;
        lv_chart_set_series_value_by_id(panel->chart, panel->series, i,
                                        point == PANEL_HISTORY_NONE ? LV_CHART_POINT_NONE : point);
    }
    lv_chart_refresh(panel->chart);
    ui_hidden_set(panel->empty, valid >= 2);
}

static void render_detail(panel_device_id_t id, const panel_device_t *device,
                          const panel_history_t *history, bool broker_connected)
{
    const severity_t severity = device_severity(device, broker_connected);
    const bool fresh = device_fresh(device, broker_connected);
    char status[48];
    status_text(device, broker_connected, status, sizeof(status));
    ui_label_set(detail_name, device_names[id]);
    ui_label_set(detail_status, status);
    ui_text_color_set(detail_status, severity_color(severity));
    ui_hidden_set(detail_caption, device->gauge_count == 0);
    ui_hidden_set(detail_camera_button, id != PANEL_DEVICE_PRINTER);

    const int count = device->gauge_count;
    const int block = count * DETAIL_PANEL_PITCH - (DETAIL_PANEL_PITCH - DETAIL_RING);
    const int top = DETAIL_TOP + (DETAIL_BOTTOM - DETAIL_TOP - block) / 2;
    for (int i = 0; i < PANEL_GAUGE_MAX; ++i) {
        metric_panel_t *panel = &detail_panels[i];
        const bool present = i < count;
        ui_hidden_set(panel->arc, !present);
        ui_hidden_set(panel->chart, !present);
        if (!present) continue;
        const panel_gauge_t *gauge = &device->gauges[i];
        const lv_color_t color = gauge_color(gauge, fresh);
        const int y = top + i * DETAIL_PANEL_PITCH;
        if (lv_obj_get_y(panel->arc) != y) {
            lv_obj_set_y(panel->arc, y);
            lv_obj_set_y(panel->chart, y);
        }
        char value[12];
        if (gauge->available) snprintf(value, sizeof(value), "%.0f%%", gauge->percent);
        else snprintf(value, sizeof(value), "--");
        ui_label_set(panel->name, gauge->label);
        ui_label_set(panel->value, value);
        ui_text_color_set(panel->value, color);
        const int percent = gauge->available ? (int)(gauge->percent + 0.5f) : 0;
        if (lv_arc_get_value(panel->arc) != percent) lv_arc_set_value(panel->arc, percent);
        if (lv_color_to_u32(lv_obj_get_style_arc_color(panel->arc, LV_PART_INDICATOR)) !=
            lv_color_to_u32(color)) {
            lv_obj_set_style_arc_color(panel->arc, color, LV_PART_INDICATOR);
        }
        draw_history(panel, id, history, gauge, color);
    }
    for (unsigned i = 0; i < PANEL_FACT_MAX; ++i) {
        const bool present = i < device->fact_count;
        if (present) {
            ui_label_set(detail_facts[i].label, device->facts[i].label);
            ui_label_set(detail_facts[i].value, device->facts[i].value);
            ui_text_color_set(detail_facts[i].value, fresh ? UI_COLOR_TEXT : UI_COLOR_MUTED);
        }
        ui_hidden_set(detail_facts[i].label, !present);
        ui_hidden_set(detail_facts[i].value, !present);
    }
}

static void refresh_devices(lv_timer_t *timer)
{
    (void)timer;
    const bool connected = panel_mqtt_state().connected;
    for (unsigned i = 0; i < PANEL_DEVICE_COUNT; ++i) {
        panel_device_t device;
        panel_mqtt_get_device((panel_device_id_t)i, &device);
        render_tile(&tiles[i], &device, connected);
        if (i == selected_device) {
            panel_history_t history;
            panel_mqtt_get_history((panel_device_id_t)i, &history);
            render_detail((panel_device_id_t)i, &device, &history, connected);
        }
    }
}

static void open_device_camera(lv_event_t *event)
{
    (void)event;
    if (selected_device == PANEL_DEVICE_PRINTER) page_cameras_open(PANEL_CAM_PRINTER);
}

static void open_device_detail(lv_event_t *event)
{
    selected_device = (panel_device_id_t)(uintptr_t)lv_event_get_user_data(event);
    refresh_devices(NULL);
    ui_nav_open(UI_SCREEN_DEVICE_DETAIL);
}

/* ---- construction */

static void create_device_tile(lv_obj_t *parent, panel_device_id_t id, int x, int y,
                               int width, int height)
{
    tile_t *tile = &tiles[id];
    lv_obj_t *card = ui_card_create(parent);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, width, height);
    lv_obj_set_clickable(card, true);
    lv_obj_set_style_bg_color(card, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
    lv_obj_add_event_cb(card, open_device_detail, LV_EVENT_CLICKED, (void *)(uintptr_t)id);

    lv_obj_t *name = ui_label_create(card, &lv_font_montserrat_20, UI_COLOR_TEXT, device_names[id]);
    lv_obj_set_width(name, width - 58);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(name, 16, 7);

    tile->dot = lv_obj_create(card);
    lv_obj_remove_style_all(tile->dot);
    lv_obj_set_size(tile->dot, 10, 10);
    lv_obj_set_style_radius(tile->dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(tile->dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(tile->dot, UI_COLOR_MUTED, 0);
    lv_obj_set_clickable(tile->dot, false);
    lv_obj_align(tile->dot, LV_ALIGN_TOP_RIGHT, -16, 16);

    tile->status = ui_label_create(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "Waiting for data");
    lv_obj_set_width(tile->status, width - 32);
    lv_label_set_long_mode(tile->status, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(tile->status, 16, 32);

    unsigned slots = (unsigned)((height - SLOT_TOP - SLOT_BOTTOM_PAD) / SLOT_PITCH);
    tile->slot_count = slots > MAX_SLOTS ? MAX_SLOTS : slots;
    for (unsigned i = 0; i < tile->slot_count; ++i) {
        tile->slots[i] = create_slot(card, &lv_font_montserrat_14, 16,
                                     SLOT_TOP + (int)i * SLOT_PITCH, width - 32);
    }
}

/* Tiles share the column's height equally, so short and tall columns both end flush. */
static void build_group(lv_obj_t *parent, const group_t *group, int x, int width, int left_pad,
                        int right_pad)
{
    const int height = UI_CONTENT_HEIGHT - 2 * GROUP_TOP;
    lv_obj_t *card = ui_card_create(parent);
    lv_obj_set_pos(card, x, GROUP_TOP);
    lv_obj_set_size(card, width, height);

    lv_obj_t *title = ui_label_create(card, &lv_font_montserrat_20, UI_COLOR_TEXT, group->name);
    lv_obj_set_pos(title, 14 + left_pad, 16);

    const int tile_height = (height - GROUP_TITLE_HEIGHT - GROUP_BOTTOM_PAD -
                             (int)(group->count - 1) * TILE_GAP) / (int)group->count;
    for (unsigned i = 0; i < group->count; ++i) {
        create_device_tile(card, group->devices[i], 10 + left_pad,
                           GROUP_TITLE_HEIGHT + (int)i * (tile_height + TILE_GAP),
                           width - 20 - left_pad - right_pad, tile_height);
    }
}

static lv_obj_t *create_ring(lv_obj_t *parent, int x, metric_panel_t *panel)
{
    panel->arc = lv_arc_create(parent);
    lv_obj_set_size(panel->arc, DETAIL_RING, DETAIL_RING);
    lv_obj_set_pos(panel->arc, x, DETAIL_TOP);
    lv_arc_set_rotation(panel->arc, 135);
    lv_arc_set_bg_angles(panel->arc, 0, 270);
    lv_arc_set_range(panel->arc, 0, 100);
    lv_arc_set_value(panel->arc, 0);
    lv_obj_remove_style(panel->arc, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(panel->arc, false);
    lv_obj_set_style_arc_width(panel->arc, 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(panel->arc, 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(panel->arc, UI_COLOR_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_arc_color(panel->arc, UI_COLOR_ACCENT, LV_PART_INDICATOR);

    panel->value = ui_label_create(panel->arc, &lv_font_montserrat_24, UI_COLOR_TEXT, "--");
    lv_obj_align(panel->value, LV_ALIGN_CENTER, 0, -8);
    panel->name = ui_label_create(panel->arc, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_align(panel->name, LV_ALIGN_CENTER, 0, 16);
    return panel->arc;
}

static void create_chart(lv_obj_t *parent, int x, int width, metric_panel_t *panel)
{
    panel->chart = lv_chart_create(parent);
    lv_obj_set_size(panel->chart, width, DETAIL_RING);
    lv_obj_set_pos(panel->chart, x, DETAIL_TOP);
    lv_obj_set_clickable(panel->chart, false);
    lv_chart_set_type(panel->chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(panel->chart, PANEL_HISTORY_POINTS);
    lv_chart_set_axis_range(panel->chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(panel->chart, 3, 0);
    lv_obj_set_style_bg_color(panel->chart, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(panel->chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel->chart, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(panel->chart, 1, 0);
    lv_obj_set_style_radius(panel->chart, 8, 0);
    lv_obj_set_style_pad_all(panel->chart, 8, 0);
    lv_obj_set_style_line_color(panel->chart, UI_COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_line_width(panel->chart, 1, LV_PART_MAIN);
    lv_obj_set_style_line_width(panel->chart, 3, LV_PART_ITEMS);
    lv_obj_set_style_size(panel->chart, 0, 0, LV_PART_INDICATOR);
    panel->series = lv_chart_add_series(panel->chart, UI_COLOR_ACCENT, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(panel->chart, panel->series, LV_CHART_POINT_NONE);
    panel->empty = ui_label_create(panel->chart, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                "No history yet");
    lv_obj_center(panel->empty);
    panel->drawn_device = -1;
}

/* Left: a ring gauge and a four-hour history chart per metric. Right: the device's facts. */
static void build_detail_page(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Device details",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_DEVICES, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_DEVICES},
    });
    ui_nav_register(UI_SCREEN_DEVICE_DETAIL, page.screen, UI_SCREEN_DEVICES,
                    UI_NAV_AXIS_HORIZONTAL);

    const int pad = UI_TAB_PAD; /* clear of the tab */
    const int width = UI_CONTENT_WIDTH - 2 * UI_PAGE_MARGIN;
    lv_obj_t *card = ui_card_create(page.content);
    lv_obj_set_pos(card, UI_PAGE_MARGIN, GROUP_TOP);
    lv_obj_set_size(card, width, UI_CONTENT_HEIGHT - 2 * GROUP_TOP);

    const int left = 24 + pad;
    const int facts_x = width - 24 - DETAIL_FACT_WIDTH;
    const int metrics_right = facts_x - 16;
    detail_name = ui_label_create(card, &lv_font_montserrat_32, UI_COLOR_TEXT, "Device");
    lv_obj_set_pos(detail_name, left, 18);
    detail_status = ui_label_create(card, &lv_font_montserrat_16, UI_COLOR_MUTED, "Waiting for data");
    lv_obj_set_pos(detail_status, left, 62);
    detail_caption = ui_label_create(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "Last 4 hours");
    lv_obj_set_width(detail_caption, 200);
    lv_obj_set_style_text_align(detail_caption, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(detail_caption, metrics_right - 200, 68);

    /* A still from the device's own camera, on the camera page (one tap). */
    detail_camera_button = ui_button_create(card, "", 96, 46);
    lv_obj_delete(lv_obj_get_child(detail_camera_button, 0));
    lv_obj_t *camera_icon = ui_icon_create(detail_camera_button, UI_ICON_CAMERA, 28, UI_COLOR_TEXT,
                                           UI_COLOR_SURFACE_ALT);
    lv_obj_center(camera_icon);
    lv_obj_set_pos(detail_camera_button, width - 24 - 96, 16);
    lv_obj_add_event_cb(detail_camera_button, open_device_camera, LV_EVENT_CLICKED, NULL);
    ui_hidden_set(detail_camera_button, true);

    const int chart_x = left + DETAIL_RING + 16;
    for (unsigned i = 0; i < PANEL_GAUGE_MAX; ++i) {
        create_ring(card, left, &detail_panels[i]);
        create_chart(card, chart_x, metrics_right - chart_x, &detail_panels[i]);
        ui_hidden_set(detail_panels[i].arc, true);
        ui_hidden_set(detail_panels[i].chart, true);
    }

    lv_obj_t *divider = lv_obj_create(card);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, 1, DETAIL_BOTTOM - DETAIL_TOP);
    lv_obj_set_pos(divider, facts_x - 8, DETAIL_TOP);
    lv_obj_set_style_bg_color(divider, UI_COLOR_BORDER, 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_set_clickable(divider, false);

    for (unsigned i = 0; i < PANEL_FACT_MAX; ++i) {
        const int y = DETAIL_TOP + (int)i * DETAIL_FACT_PITCH;
        detail_facts[i].label = ui_label_create(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
        lv_obj_set_width(detail_facts[i].label, DETAIL_FACT_LABEL_WIDTH);
        lv_label_set_long_mode(detail_facts[i].label, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(detail_facts[i].label, facts_x + 8, y + 3);
        detail_facts[i].value = ui_label_create(card, &lv_font_montserrat_16, UI_COLOR_TEXT, "");
        lv_obj_set_width(detail_facts[i].value, DETAIL_FACT_WIDTH - DETAIL_FACT_LABEL_WIDTH - 8);
        lv_label_set_long_mode(detail_facts[i].value, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(detail_facts[i].value, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(detail_facts[i].value, facts_x + 8 + DETAIL_FACT_LABEL_WIDTH, y);
        ui_hidden_set(detail_facts[i].label, true);
        ui_hidden_set(detail_facts[i].value, true);
    }
}

void page_devices_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Devices",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_HOME, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_HOME},
        .right_tab = {UI_ICON_ENERGY, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_ENERGY},
    });
    ui_nav_register(UI_SCREEN_DEVICES, page.screen, UI_SCREEN_HOME, UI_NAV_AXIS_HORIZONTAL);

    /* Cards run to the margin and are notched around the tabs; the outer columns keep their
     * content clear of them, and are wider by that much so all tiles match. */
    const int pad = UI_TAB_PAD;
    const int column_width = (UI_CONTENT_WIDTH - 2 * UI_PAGE_MARGIN - 2 * pad -
                              (GROUP_COUNT - 1) * GROUP_GAP) / GROUP_COUNT;
    int x = UI_PAGE_MARGIN;
    for (unsigned i = 0; i < GROUP_COUNT; ++i) {
        const int left_pad = i == 0 ? pad : 0;
        const int right_pad = i == GROUP_COUNT - 1 ? pad : 0;
        build_group(page.content, &groups[i], x, column_width + left_pad + right_pad, left_pad,
                    right_pad);
        x += column_width + left_pad + right_pad + GROUP_GAP;
    }
    build_detail_page();
    refresh_devices(NULL);
    lv_timer_create(refresh_devices, 1000, NULL);
}
