#include <stdint.h>
#include <string.h>

#include "board_waveshare_7b.h"
#include "esp_log.h"
#include "panel_mqtt.h"
#include "ota_service.h"
#include "settings_store.h"
#include "ui_idle.h"
#include "ui_nav.h"
#include "ui_pages.h"
#include "ui_status.h"
#include "ui_template.h"
#include "ui_theme.h"
#include "wifi_service.h"

/* Settings page: brightness, Wi-Fi and MQTT entry points, and the broker editor. Device info lives in the footer popup. */

static const char *TAG = "ui_settings";

static lv_obj_t *settings_screen;
static lv_obj_t *brightness_value;
/* Stepper buttons change a value at once; flash is written once the taps stop. */
#define SAVE_DELAY_MS 1500

static lv_obj_t *idle_value;
static lv_obj_t *night_start_value;
static lv_obj_t *night_end_value;
static lv_obj_t *night_switch;
static lv_timer_t *night_save_timer;
static bool night_pending_on;
static uint8_t night_pending_start, night_pending_end;
static lv_timer_t *idle_save_timer;
static uint8_t idle_pending; /* shown on the card; written to flash once taps stop */
static const uint8_t idle_choices[] = {0, 1, 2, 5, 10, 15, 30, 60};
static lv_obj_t *wifi_summary;
static lv_obj_t *broker_summary;
static lv_obj_t *broker_editor;
static lv_obj_t *broker_keyboard;
static lv_obj_t *broker_uri;
static lv_obj_t *broker_username;
static lv_obj_t *broker_password;
static lv_obj_t *broker_feedback;

static void update_brightness_label(int value)
{
    lv_label_set_text_fmt(brightness_value, "%d%%", value);
}

static void brightness_changed(lv_event_t *event)
{
    const int value = lv_slider_get_value(lv_event_get_target_obj(event));
    update_brightness_label(value);
    esp_err_t err = board_waveshare_7b_set_brightness((uint8_t)value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Preview brightness: %s", esp_err_to_name(err));
    }
}

static unsigned idle_choice_index(uint8_t minutes)
{
    unsigned best = 0;
    for (unsigned i = 0; i < sizeof(idle_choices); ++i) {
        if (idle_choices[i] <= minutes) best = i;
    }
    return best;
}

static void show_idle_value(uint8_t minutes)
{
    if (minutes) lv_label_set_text_fmt(idle_value, "%u min", minutes);
    else lv_label_set_text(idle_value, "Never");
}

/* (Re)start a one-shot save timer; the callback clears its slot and deletes the timer. */
static void save_soon(lv_timer_t **slot, lv_timer_cb_t callback)
{
    if (*slot) lv_timer_reset(*slot);
    else *slot = lv_timer_create(callback, SAVE_DELAY_MS, NULL);
}

static void persist_idle(lv_timer_t *timer)
{
    idle_save_timer = NULL;
    lv_timer_delete(timer);
    esp_err_t err = settings_store_set_idle_minutes(idle_pending);
    if (err != ESP_OK) ESP_LOGE(TAG, "Persist idle time: %s", esp_err_to_name(err));
}

static void idle_step(lv_event_t *event)
{
    const int direction = lv_event_get_user_data(event) ? 1 : -1;
    int index = (int)idle_choice_index(idle_pending) + direction;
    if (index < 0 || index >= (int)sizeof(idle_choices)) return;
    idle_pending = idle_choices[index];
    show_idle_value(idle_pending);
    save_soon(&idle_save_timer, persist_idle);
}

static void zone_changed(lv_event_t *event)
{
    const uint16_t selected = lv_dropdown_get_selected(lv_event_get_target_obj(event));
    esp_err_t err = settings_store_set_timezone((uint8_t)selected);
    if (err != ESP_OK) ESP_LOGE(TAG, "Persist time zone: %s", esp_err_to_name(err));
}

static void show_night_values(void)
{
    lv_label_set_text_fmt(night_start_value, "%02u:00", night_pending_start);
    lv_label_set_text_fmt(night_end_value, "%02u:00", night_pending_end);
    const lv_color_t color = night_pending_on ? UI_COLOR_ACCENT : UI_COLOR_MUTED;
    lv_obj_set_style_text_color(night_start_value, color, 0);
    lv_obj_set_style_text_color(night_end_value, color, 0);
}

static void persist_night(lv_timer_t *timer)
{
    night_save_timer = NULL;
    lv_timer_delete(timer);
    esp_err_t err = settings_store_set_night(night_pending_on, night_pending_start, night_pending_end);
    if (err != ESP_OK) ESP_LOGE(TAG, "Persist night mode: %s", esp_err_to_name(err));
}

static void night_changed(void)
{
    show_night_values();
    save_soon(&night_save_timer, persist_night);
}

/* user data: 0 start earlier, 1 start later, 2 end earlier, 3 end later */
static void night_step(lv_event_t *event)
{
    const uintptr_t which = (uintptr_t)lv_event_get_user_data(event);
    uint8_t *hour = which < 2 ? &night_pending_start : &night_pending_end;
    *hour = (uint8_t)((*hour + (which & 1 ? 1 : 23)) % 24);
    night_changed();
}

static void night_toggled(lv_event_t *event)
{
    night_pending_on = lv_obj_has_state(lv_event_get_target_obj(event), LV_STATE_CHECKED);
    night_changed();
}

static void idle_preview(lv_event_t *event)
{
    (void)event;
    ui_idle_show();
}

static void brightness_released(lv_event_t *event)
{
    const uint8_t value = (uint8_t)lv_slider_get_value(lv_event_get_target_obj(event));
    esp_err_t err = settings_store_set_brightness(value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Persist brightness: %s", esp_err_to_name(err));
    }
}

/* Card with a title and subtitle; returns the card. The subtitle is child index 1. */
static lv_obj_t *create_setting_card(lv_obj_t *parent, const char *title, const char *subtitle)
{
    lv_obj_t *card = ui_card_create(parent);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, 96);

    lv_obj_t *title_label = lv_label_create(card);
    lv_label_set_text(title_label, title);
    lv_obj_set_style_text_color(title_label, UI_COLOR_TEXT, 0);
    lv_obj_align(title_label, LV_ALIGN_TOP_LEFT, 22, 16);

    lv_obj_t *subtitle_label = lv_label_create(card);
    lv_label_set_text(subtitle_label, subtitle);
    lv_obj_set_style_text_font(subtitle_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(subtitle_label, UI_COLOR_MUTED, 0);
    lv_obj_align(subtitle_label, LV_ALIGN_TOP_LEFT, 22, 52);
    return card;
}

/* ---- broker editor --------------------------------------------------- */

static void close_broker(lv_event_t *event)
{
    (void)event;
    lv_obj_delete(broker_editor);
    broker_editor = NULL;
    broker_keyboard = NULL;
}

static void apply_broker(lv_event_t *event)
{
    (void)event;
    panel_broker_config_t config = {0};
    strlcpy(config.uri, lv_textarea_get_text(broker_uri), sizeof(config.uri));
    strlcpy(config.username, lv_textarea_get_text(broker_username), sizeof(config.username));
    strlcpy(config.password, lv_textarea_get_text(broker_password), sizeof(config.password));
    if (!panel_mqtt_configure(&config)) {
        lv_label_set_text(broker_feedback, "Enter an MQTT broker URI with a supported scheme.");
        return;
    }
    close_broker(NULL);
}

static void broker_keyboard_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CANCEL) {
        lv_obj_set_hidden(broker_keyboard, true);
    }
}

static void show_broker(lv_event_t *event)
{
    (void)event;
    if (broker_editor) {
        return;
    }
    broker_editor = lv_obj_create(settings_screen);
    lv_obj_set_size(broker_editor, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_pos(broker_editor, 0, 0);
    lv_obj_set_style_pad_all(broker_editor, 0, 0);
    lv_obj_set_style_border_width(broker_editor, 0, 0);
    lv_obj_set_style_radius(broker_editor, 0, 0);
    lv_obj_set_scrollable(broker_editor, false);
    ui_style_screen(broker_editor);

    lv_obj_t *back = ui_button_create(broker_editor, LV_SYMBOL_LEFT, 64, 52);
    lv_obj_set_pos(back, 28, 18);
    lv_obj_add_event_cb(back, close_broker, LV_EVENT_CLICKED, NULL);
    lv_obj_t *connect = ui_button_create(broker_editor, "Connect", 156, 52);
    lv_obj_set_pos(connect, 838, 18);
    lv_obj_add_event_cb(connect, apply_broker, LV_EVENT_CLICKED, NULL);
    lv_obj_t *title = lv_label_create(broker_editor);
    lv_label_set_text(title, "MQTT server");
    lv_obj_set_pos(title, 110, 32);

    broker_keyboard = lv_keyboard_create(broker_editor);
    lv_obj_set_size(broker_keyboard, 980, 285);
    lv_obj_align(broker_keyboard, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_add_event_cb(broker_keyboard, broker_keyboard_event, LV_EVENT_CANCEL, NULL);

    broker_uri = ui_field_create(broker_editor, "Broker URI", 30, 82, 964, false, broker_keyboard);
    broker_username = ui_field_create(broker_editor, "Username", 30, 165, 460, false, broker_keyboard);
    broker_password = ui_field_create(broker_editor, "Password", 534, 165, 460, true, broker_keyboard);
    lv_textarea_set_max_length(broker_uri, sizeof(((panel_broker_config_t *)0)->uri) - 1);
    lv_textarea_set_max_length(broker_username, sizeof(((panel_broker_config_t *)0)->username) - 1);
    lv_textarea_set_max_length(broker_password, sizeof(((panel_broker_config_t *)0)->password) - 1);
    broker_feedback = lv_label_create(broker_editor);
    lv_label_set_text(broker_feedback, "Broker settings are stored in internal flash.");
    lv_obj_set_style_text_color(broker_feedback, UI_COLOR_MUTED, 0);
    lv_obj_set_pos(broker_feedback, 34, 251);
    lv_obj_send_event(broker_uri, LV_EVENT_FOCUSED, NULL);
}

/* ---- summaries ------------------------------------------------------- */

static void refresh_summaries(lv_timer_t *timer)
{
    (void)timer;
    wifi_service_snapshot_t snapshot;
    wifi_service_get_snapshot(&snapshot);
    const wifi_profile_t *profile = settings_store_get_wifi();
    if (!profile || !profile->ssid[0]) {
        lv_label_set_text(wifi_summary, "Not configured");
    } else if (snapshot.state == WIFI_SERVICE_CONNECTED) {
        lv_label_set_text_fmt(wifi_summary, "%s  |  %s", profile->ssid,
                              snapshot.ip_address[0] ? snapshot.ip_address : "Connected");
    } else if (snapshot.state == WIFI_SERVICE_CONNECTING) {
        lv_label_set_text_fmt(wifi_summary, "%s  |  Connecting...", profile->ssid);
    } else if (snapshot.state == WIFI_SERVICE_ERROR) {
        lv_label_set_text_fmt(wifi_summary, "%s  |  Connection failed", profile->ssid);
    } else {
        lv_label_set_text_fmt(wifi_summary, "%s  |  Disconnected", profile->ssid);
    }

    panel_mqtt_state_t state = panel_mqtt_state();
    ui_level_t level;
    lv_label_set_text(broker_summary, ui_status_server(&state, &level));
}

/* ---- software update ------------------------------------------------- */

static lv_obj_t *update_summary;
static lv_obj_t *update_button;

static void run_update_action(lv_event_t *event)
{
    (void)event;
    ota_status_t ota;
    ota_service_get_status(&ota);
    const bool started = ota.available[0] ? ota_service_install() : ota_service_check();
    if (!started) ui_label_set(update_summary, "Not possible right now - check Wi-Fi");
}

static void refresh_update(lv_timer_t *timer)
{
    (void)timer;
    ota_status_t ota;
    ota_service_get_status(&ota);
    char text[128];
    switch (ota.state) {
    case OTA_NOT_CONFIGURED: snprintf(text, sizeof(text), "%s  |  Updates not set up", ota.current); break;
    case OTA_CHECKING: snprintf(text, sizeof(text), "Checking..."); break;
    case OTA_UP_TO_DATE: snprintf(text, sizeof(text), "%s  |  Up to date", ota.current); break;
    case OTA_AVAILABLE: snprintf(text, sizeof(text), "%s is available (running %s)", ota.available, ota.current); break;
    case OTA_DOWNLOADING: snprintf(text, sizeof(text), "Downloading %s... %d%%", ota.available, ota.progress); break;
    case OTA_RESTARTING: snprintf(text, sizeof(text), "Installed - restarting"); break;
    case OTA_FAILED: snprintf(text, sizeof(text), "%s", ota.error); break;
    default:
        if (ota.rolled_back[0]) {
            snprintf(text, sizeof(text), "%s  |  %s failed to start and was rolled back", ota.current, ota.rolled_back);
        } else {
            snprintf(text, sizeof(text), "%s", ota.current);
        }
    }
    ui_label_set(update_summary, text);
    const bool busy = ota.state == OTA_CHECKING || ota.state == OTA_DOWNLOADING || ota.state == OTA_RESTARTING;
    ui_hidden_set(update_button, busy || ota.state == OTA_NOT_CONFIGURED);
    ui_label_set(lv_obj_get_child(update_button, 0), ota.available[0] ? "Install" : "Check");
}

/* ---- page ------------------------------------------------------------ */

static lv_obj_t *add_action(lv_obj_t *card, const char *text, lv_event_cb_t callback, void *user_data)
{
    lv_obj_t *button = ui_button_create(card, text, 150, 54);
    lv_obj_align(button, LV_ALIGN_RIGHT_MID, -20, 0);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, user_data);
    return button;
}

void page_settings_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Settings",
        .action_symbol = LV_SYMBOL_LEFT, /* back to the page that opened Settings */
        .action_cb = ui_nav_event_back,
    });
    settings_screen = page.screen;
    ui_nav_register_overlay(UI_SCREEN_SETTINGS, settings_screen, UI_NAV_AXIS_VERTICAL);

    lv_obj_t *list = lv_obj_create(page.content);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, 940, UI_CONTENT_HEIGHT - 8);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 10, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    lv_obj_t *display_card = create_setting_card(list, "Brightness", "Stored in internal flash");
    brightness_value = lv_label_create(display_card);
    lv_obj_set_style_text_color(brightness_value, UI_COLOR_ACCENT, 0);
    lv_obj_align(brightness_value, LV_ALIGN_TOP_RIGHT, -22, 16);
    lv_obj_t *slider = lv_slider_create(display_card);
    lv_obj_set_size(slider, 430, 18);
    lv_slider_set_range(slider, 5, 100);
    lv_slider_set_value(slider, settings_store_get()->brightness, LV_ANIM_OFF);
    lv_obj_align(slider, LV_ALIGN_RIGHT_MID, -28, 18);
    lv_obj_set_style_bg_color(slider, UI_COLOR_SURFACE_ALT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, UI_COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, UI_COLOR_TEXT, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 8, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, brightness_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, brightness_released, LV_EVENT_RELEASED, NULL);
    update_brightness_label(settings_store_get()->brightness);

    lv_obj_t *idle_card = create_setting_card(list, "Idle clock", "Clock, date, weather and alerts on a dark screen");
    lv_obj_t *more = ui_button_create(idle_card, "+", 64, 54);
    lv_obj_align(more, LV_ALIGN_RIGHT_MID, -20, 0);
    lv_obj_add_event_cb(more, idle_step, LV_EVENT_CLICKED, (void *)1);
    idle_value = lv_label_create(idle_card);
    lv_obj_set_width(idle_value, 110);
    lv_obj_set_style_text_align(idle_value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(idle_value, UI_COLOR_ACCENT, 0);
    lv_obj_align(idle_value, LV_ALIGN_RIGHT_MID, -94, 0);
    lv_obj_t *less = ui_button_create(idle_card, "-", 64, 54);
    lv_obj_align(less, LV_ALIGN_RIGHT_MID, -214, 0);
    lv_obj_add_event_cb(less, idle_step, LV_EVENT_CLICKED, NULL);
    lv_obj_t *preview = ui_button_create(idle_card, "Preview", 130, 54);
    lv_obj_align(preview, LV_ALIGN_RIGHT_MID, -294, 0);
    lv_obj_add_event_cb(preview, idle_preview, LV_EVENT_CLICKED, NULL);
    idle_pending = settings_store_get()->idle_minutes;
    show_idle_value(idle_pending);

    lv_obj_t *night_card = create_setting_card(list, "Night mode", "Screen off instead of the clock");
    const struct {
        const char *text;
        int x;
        uintptr_t id;
    } night_buttons[] = {{"-", -472, 0}, {"+", -298, 1}, {"-", -194, 2}, {"+", -20, 3}};
    for (unsigned i = 0; i < 4; ++i) {
        lv_obj_t *button = ui_button_create(night_card, night_buttons[i].text, 64, 54);
        lv_obj_align(button, LV_ALIGN_RIGHT_MID, night_buttons[i].x, 0);
        lv_obj_add_event_cb(button, night_step, LV_EVENT_CLICKED, (void *)night_buttons[i].id);
    }
    night_start_value = lv_label_create(night_card);
    lv_obj_set_width(night_start_value, 110);
    lv_obj_set_style_text_align(night_start_value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(night_start_value, LV_ALIGN_RIGHT_MID, -368, 8);
    night_end_value = lv_label_create(night_card);
    lv_obj_set_width(night_end_value, 110);
    lv_obj_set_style_text_align(night_end_value, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(night_end_value, LV_ALIGN_RIGHT_MID, -90, 8);
    lv_obj_t *from = lv_label_create(night_card);
    lv_label_set_text(from, "From");
    lv_obj_set_style_text_font(from, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(from, UI_COLOR_MUTED, 0);
    lv_obj_align_to(from, night_start_value, LV_ALIGN_OUT_TOP_MID, 0, -2);
    lv_obj_t *to = lv_label_create(night_card);
    lv_label_set_text(to, "To");
    lv_obj_set_style_text_font(to, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(to, UI_COLOR_MUTED, 0);
    lv_obj_align_to(to, night_end_value, LV_ALIGN_OUT_TOP_MID, 0, -2);
    night_switch = lv_switch_create(night_card);
    lv_obj_align(night_switch, LV_ALIGN_RIGHT_MID, -560, 0);
    lv_obj_add_event_cb(night_switch, night_toggled, LV_EVENT_VALUE_CHANGED, NULL);
    night_pending_on = settings_store_get()->night_on;
    night_pending_start = settings_store_get()->night_start;
    night_pending_end = settings_store_get()->night_end;
    if (night_pending_on) lv_obj_add_state(night_switch, LV_STATE_CHECKED);
    show_night_values();

    lv_obj_t *zone_card = create_setting_card(list, "Time zone", "Daylight saving follows the zone's rules");
    lv_obj_t *zone = lv_dropdown_create(zone_card);
    char *names = lv_malloc(settings_store_timezone_count() * 40);
    if (names) {
        names[0] = '\0';
        for (unsigned i = 0; i < settings_store_timezone_count(); ++i) {
            if (i) strcat(names, "\n");
            strcat(names, settings_store_timezone_name(i));
        }
        lv_dropdown_set_options(zone, names); /* LVGL keeps its own copy */
        lv_free(names);
    }
    lv_dropdown_set_selected(zone, settings_store_get()->timezone);
    lv_obj_set_size(zone, 360, 54);
    lv_obj_align(zone, LV_ALIGN_RIGHT_MID, -20, 0);
    lv_obj_set_style_text_font(zone, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(zone, UI_COLOR_TEXT, 0);
    lv_obj_set_style_bg_color(zone, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_border_color(zone, UI_COLOR_BORDER, 0);
    lv_obj_t *zone_list = lv_dropdown_get_list(zone);
    lv_obj_set_style_text_font(zone_list, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(zone_list, UI_COLOR_TEXT, 0);
    lv_obj_set_style_bg_color(zone_list, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_border_color(zone_list, UI_COLOR_BORDER, 0);
    lv_obj_set_style_bg_color(zone_list, UI_COLOR_ACCENT_SURFACE, LV_PART_SELECTED | LV_STATE_CHECKED);
    lv_obj_set_style_max_height(zone_list, 300, 0);
    lv_obj_add_event_cb(zone, zone_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *wifi_card = create_setting_card(list, "Wi-Fi", "Not configured");
    wifi_summary = lv_obj_get_child(wifi_card, 1);
    add_action(wifi_card, "Configure", ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_WIFI);

    lv_obj_t *mqtt_card = create_setting_card(list, "MQTT server", "Not configured");
    broker_summary = lv_obj_get_child(mqtt_card, 1);
    add_action(mqtt_card, "Configure", show_broker, NULL);

    lv_obj_t *update_card = create_setting_card(list, "Software update", "");
    update_summary = lv_obj_get_child(update_card, 1);
    update_button = add_action(update_card, "Check", run_update_action, NULL);
    refresh_update(NULL);
    lv_timer_create(refresh_update, 500, NULL);

    refresh_summaries(NULL);
    lv_timer_create(refresh_summaries, 1000, NULL);
}
