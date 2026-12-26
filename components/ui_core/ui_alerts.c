#include "ui_alerts.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "ui_theme.h"

#define DIALOG_W 900
#define DIALOG_H 520
#define ROW_H 56
#define BANNER_MS 12000

static panel_alerts_t *list_data; /* UI task only; in PSRAM, it is too large for the stack or internal RAM */
static ui_alerts_summary_t summary;
#define snapshot (*list_data)

static lv_obj_t *overlay;
static lv_obj_t *list;
static lv_obj_t *stale_note;
static lv_obj_t *dismiss_all;
static lv_timer_t *refresh_timer;
static uint32_t shown_revision;
static bool shown_online;
static char row_ids[PANEL_ALERTS][sizeof(((panel_alert_t *)0)->id)];

static lv_obj_t *banner;
static char banner_id[sizeof(((panel_alert_t *)0)->id)]; /* the alert the banner is about */
static lv_timer_t *banner_timer;
static char announced[PANEL_ALERTS][sizeof(((panel_alert_t *)0)->id)]; /* critical ids already shown */

static lv_color_t severity_color(panel_alert_severity_t severity)
{
    return severity == PANEL_ALERT_CRIT ? UI_COLOR_BAD : severity == PANEL_ALERT_WARN ? UI_COLOR_WARN : UI_COLOR_ACCENT;
}

static void age_text(time_t at, char *out, size_t size)
{
    const time_t now = time(NULL);
    if (!at || now < at) {
        out[0] = '\0';
        return;
    }
    const long seconds = (long)(now - at);
    if (seconds < 90) snprintf(out, size, "Just now");
    else if (seconds < 5400) snprintf(out, size, "%ld min ago", (seconds + 30) / 60);
    else if (seconds < 172800) snprintf(out, size, "%ld h ago", (seconds + 1800) / 3600);
    else snprintf(out, size, "%ld days ago", seconds / 86400);
}

/* ---- banner ---------------------------------------------------------- */

static void hide_banner(lv_timer_t *timer)
{
    (void)timer;
    if (banner_timer) {
        lv_timer_delete(banner_timer);
        banner_timer = NULL;
    }
    if (banner) {
        lv_obj_delete_async(banner);
        banner = NULL;
    }
    banner_id[0] = '\0';
}

static void banner_tapped(lv_event_t *event)
{
    (void)event;
    hide_banner(NULL);
    ui_alerts_open();
}

static void show_banner(const panel_alert_t *alert)
{
    hide_banner(NULL);
    strlcpy(banner_id, alert->id, sizeof(banner_id));
    banner = lv_obj_create(lv_layer_top());
    lv_obj_set_size(banner, 760, 56);
    lv_obj_align(banner, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_scrollable(banner, false);
    lv_obj_set_style_radius(banner, 16, 0);
    lv_obj_set_style_bg_color(banner, UI_COLOR_BAD, 0);
    lv_obj_set_style_bg_opa(banner, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(banner, 0, 0);
    lv_obj_set_style_pad_all(banner, 0, 0);
    lv_obj_add_event_cb(banner, banner_tapped, LV_EVENT_CLICKED, NULL);

    lv_obj_t *bell = ui_label_create(banner, &lv_font_montserrat_24, UI_COLOR_BACKGROUND, LV_SYMBOL_BELL);
    lv_obj_align(bell, LV_ALIGN_LEFT_MID, 22, 0);
    lv_obj_t *text = ui_label_create(banner, &lv_font_montserrat_16, UI_COLOR_BACKGROUND, alert->text);
    lv_label_set_long_mode(text, LV_LABEL_LONG_DOT);
    lv_obj_set_width(text, 560);
    lv_obj_align(text, LV_ALIGN_LEFT_MID, 66, 0);
    lv_obj_t *hint = ui_label_create(banner, &lv_font_montserrat_14, UI_COLOR_BACKGROUND, "Tap to view");
    lv_obj_align(hint, LV_ALIGN_RIGHT_MID, -22, 0);

    banner_timer = lv_timer_create(hide_banner, BANNER_MS, NULL);
    lv_timer_set_repeat_count(banner_timer, 1);
}

static bool was_announced(const char *id)
{
    for (unsigned i = 0; i < PANEL_ALERTS; ++i) {
        if (!strcmp(announced[i], id)) return true;
    }
    return false;
}

/* Announce one new critical alert; forget ids that are gone so a recurrence is announced again. */
static void announce_new_critical(void)
{
    char kept[PANEL_ALERTS][sizeof(announced[0])] = {{0}};
    unsigned kept_count = 0;
    const panel_alert_t *fresh = NULL;
    for (unsigned i = 0; i < snapshot.count; ++i) {
        const panel_alert_t *alert = &snapshot.items[i];
        if (alert->severity != PANEL_ALERT_CRIT) continue;
        if (was_announced(alert->id)) {
            strlcpy(kept[kept_count++], alert->id, sizeof(kept[0]));
        } else if (!fresh) {
            fresh = alert;
        }
    }
    if (fresh) {
        strlcpy(kept[kept_count++], fresh->id, sizeof(kept[0]));
        if (!overlay) show_banner(fresh); /* with the list open, the person is already looking at it */
    }
    memcpy(announced, kept, sizeof(announced));
}

const ui_alerts_summary_t *ui_alerts_poll(void)
{
    if (!list_data) {
        list_data = heap_caps_calloc(1, sizeof(*list_data), MALLOC_CAP_SPIRAM);
        if (!list_data) return &summary;
    }
    panel_mqtt_get_alerts(&snapshot);
    summary.count = snapshot.count;
    summary.top = snapshot.count ? &snapshot.items[0] : NULL;
    summary.worst = PANEL_ALERT_INFO;
    for (unsigned i = 0; i < snapshot.count; ++i) {
        if (snapshot.items[i].severity > summary.worst) summary.worst = snapshot.items[i].severity;
    }
    if (banner) { /* an alert that has cleared (or been dismissed) takes its banner with it */
        bool listed = false;
        for (unsigned i = 0; i < snapshot.count; ++i) listed |= !strcmp(snapshot.items[i].id, banner_id);
        if (!listed) hide_banner(NULL);
    }
    if (snapshot.present) announce_new_critical();
    return &summary;
}

/* ---- popup ----------------------------------------------------------- */

static void close_popup(lv_event_t *event)
{
    /* Taps on the dialog bubble up to the overlay; only a tap on the overlay itself closes it. */
    if (event && lv_event_get_target(event) != lv_event_get_current_target(event) &&
        lv_event_get_user_data(event) == NULL) {
        return;
    }
    if (refresh_timer) {
        lv_timer_delete(refresh_timer);
        refresh_timer = NULL;
    }
    if (overlay) {
        lv_obj_delete_async(overlay);
        overlay = NULL;
        list = stale_note = dismiss_all = NULL;
    }
}

static void dismiss_one(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_target_obj(event);
    if (!panel_mqtt_send_alert_dismiss(lv_event_get_user_data(event))) return;
    lv_obj_add_state(button, LV_STATE_DISABLED); /* the gateway republishes the list without it */
    lv_label_set_text(lv_obj_get_child(button, 0), "...");
}

static void dismiss_everything(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_target_obj(event);
    if (!panel_mqtt_send_alert_dismiss(NULL)) return;
    lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void add_row(unsigned index, const panel_alert_t *alert, bool can_dismiss)
{
    lv_obj_t *row = lv_obj_create(list);
    lv_obj_set_size(row, LV_PCT(100), ROW_H);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_style_radius(row, 14, 0);
    lv_obj_set_style_bg_color(row, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);

    lv_obj_t *dot = lv_obj_create(row);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 12, 12);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, severity_color(alert->severity), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, 20, 0);

    char age[24];
    age_text(alert->at, age, sizeof(age));
    lv_obj_t *text = ui_label_create(row, &lv_font_montserrat_16, UI_COLOR_TEXT, alert->text);
    lv_label_set_long_mode(text, LV_LABEL_LONG_DOT);
    lv_obj_set_width(text, 560);
    lv_obj_align(text, LV_ALIGN_LEFT_MID, 48, age[0] ? -10 : 0);
    if (age[0]) {
        lv_obj_t *when = ui_label_create(row, &lv_font_montserrat_14, UI_COLOR_MUTED, age);
        lv_obj_align(when, LV_ALIGN_LEFT_MID, 48, 12);
    }

    strlcpy(row_ids[index], alert->id, sizeof(row_ids[index]));
    lv_obj_t *button = ui_button_create(row, "Dismiss", 130, 40);
    lv_obj_align(button, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_add_event_cb(button, dismiss_one, LV_EVENT_CLICKED, row_ids[index]);
    if (!can_dismiss) lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    if (!list) return;
    const panel_mqtt_state_t mqtt = panel_mqtt_state();
    const bool can_dismiss = mqtt.connected && mqtt.gateway_online;
    ui_hidden_set(stale_note, can_dismiss);
    if (snapshot.revision == shown_revision && can_dismiss == shown_online) return;
    shown_revision = snapshot.revision;
    shown_online = can_dismiss;

    lv_obj_clean(list);
    if (!snapshot.present || snapshot.count == 0) {
        lv_obj_t *empty = ui_label_create(list, &lv_font_montserrat_24, UI_COLOR_MUTED,
                                          snapshot.present ? LV_SYMBOL_OK "  No active alerts" : "Waiting for the gateway");
        lv_obj_set_style_pad_top(empty, 120, 0);
        lv_obj_set_width(empty, LV_PCT(100));
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
    }
    for (unsigned i = 0; i < snapshot.count; ++i) add_row(i, &snapshot.items[i], can_dismiss);
    if (can_dismiss && snapshot.count > 0) lv_obj_remove_state(dismiss_all, LV_STATE_DISABLED);
    else lv_obj_add_state(dismiss_all, LV_STATE_DISABLED);
}

void ui_alerts_open(void)
{
    if (overlay) return;
    ui_alerts_poll();
    if (!list_data) return; /* out of PSRAM */
    hide_banner(NULL);
    overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_70, 0);
    lv_obj_set_clickable(overlay, true);
    lv_obj_add_event_cb(overlay, close_popup, LV_EVENT_CLICKED, NULL);

    lv_obj_t *dialog = lv_obj_create(overlay);
    lv_obj_set_size(dialog, DIALOG_W, DIALOG_H);
    lv_obj_center(dialog);
    lv_obj_set_scrollable(dialog, false);
    lv_obj_set_style_radius(dialog, 24, 0);
    lv_obj_set_style_bg_color(dialog, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_opa(dialog, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dialog, 1, 0);
    lv_obj_set_style_border_color(dialog, UI_COLOR_BORDER, 0);
    lv_obj_set_style_pad_all(dialog, 0, 0);

    lv_obj_t *title = ui_label_create(dialog, &lv_font_montserrat_24, UI_COLOR_TEXT, "Alerts");
    lv_obj_set_pos(title, 30, 22);
    stale_note = ui_label_create(dialog, &lv_font_montserrat_14, UI_COLOR_WARN,
                                 "Gateway offline: this list may be out of date");
    lv_obj_align(stale_note, LV_ALIGN_TOP_RIGHT, -30, 30);

    list = lv_obj_create(dialog);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, DIALOG_W - 60, 340);
    lv_obj_set_pos(list, 30, 68);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 6, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *close = ui_button_create(dialog, "Close", 150, 50);
    lv_obj_align(close, LV_ALIGN_BOTTOM_RIGHT, -30, -20);
    lv_obj_add_event_cb(close, close_popup, LV_EVENT_CLICKED, close);
    dismiss_all = ui_button_create(dialog, "Dismiss all", 170, 50);
    lv_obj_align(dismiss_all, LV_ALIGN_BOTTOM_RIGHT, -200, -20);
    lv_obj_add_event_cb(dismiss_all, dismiss_everything, LV_EVENT_CLICKED, NULL);

    shown_revision = UINT32_MAX;
    ui_alerts_poll();
    refresh(NULL);
    refresh_timer = lv_timer_create(refresh, 1000, NULL);
}
