#include <stdint.h>
#include <string.h>

#include "board_waveshare_7b.h"
#include "esp_log.h"
#include "panel_mqtt.h"
#include "ota_service.h"
#include "settings_store.h"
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
