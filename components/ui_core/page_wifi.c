#include <stdint.h>
#include <string.h>

#include "board_waveshare_7b.h"
#include "esp_log.h"
#include "settings_store.h"
#include "ui_nav.h"
#include "ui_pages.h"
#include "ui_status.h"
#include "ui_template.h"
#include "ui_theme.h"
#include "wifi_service.h"

/* Wi-Fi page: scan results, and the credentials editor for the selected network. */

static const char *TAG = "ui_wifi";

static lv_obj_t *wifi_screen;
static lv_obj_t *wifi_status_label;
static lv_obj_t *wifi_network_list;
static lv_obj_t *wifi_editor;
static lv_obj_t *wifi_keyboard;
static lv_obj_t *wifi_password;
static lv_obj_t *wifi_identity;
static lv_obj_t *wifi_username;
static lv_obj_t *wifi_domain;
static lv_obj_t *wifi_editor_error;
static lv_obj_t *wifi_eap_method;
static wifi_service_snapshot_t wifi_snapshot;
static wifi_network_t selected_network;
static wifi_service_state_t rendered_wifi_state = (wifi_service_state_t)-1;
static size_t rendered_network_count = SIZE_MAX;

static void connect_selected_network(lv_event_t *event);

static void wifi_keyboard_event(lv_event_t *event)
{
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_CANCEL) {
        lv_obj_set_hidden(wifi_keyboard, true);
    } else if (code == LV_EVENT_READY) {
        connect_selected_network(NULL);
    }
}

static void password_visibility_changed(lv_event_t *event)
{
    lv_obj_t *icon = lv_event_get_user_data(event);
    const bool was_hidden = lv_textarea_get_password_mode(wifi_password);
    lv_textarea_set_password_mode(wifi_password, !was_hidden);
    lv_label_set_text(icon, was_hidden ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
}
static void close_wifi_editor(lv_event_t *event)
{
    (void)event;
    if (wifi_editor != NULL) {
        lv_obj_delete(wifi_editor);
        wifi_editor = NULL;
        wifi_keyboard = NULL;
    }
}

static void connect_selected_network(lv_event_t *event)
{
    (void)event;
    wifi_profile_t profile = {0};
    profile.type = selected_network.enterprise ? WIFI_PROFILE_ENTERPRISE : WIFI_PROFILE_PERSONAL;
    strlcpy(profile.ssid, selected_network.ssid, sizeof(profile.ssid));
    strlcpy(profile.password, lv_textarea_get_text(wifi_password), sizeof(profile.password));

    if (selected_network.enterprise) {
        strlcpy(profile.identity, lv_textarea_get_text(wifi_identity), sizeof(profile.identity));
        strlcpy(profile.username, lv_textarea_get_text(wifi_username), sizeof(profile.username));
        strlcpy(profile.server_domain, lv_textarea_get_text(wifi_domain), sizeof(profile.server_domain));
        if (!profile.server_domain[0]) {
            lv_label_set_text(wifi_editor_error, "Enter the server domain your network publishes");
            return;
        }
        profile.eap_method = lv_dropdown_get_selected(wifi_eap_method) == 0
                                 ? WIFI_EAP_TTLS_MSCHAPV2
                                 : WIFI_EAP_PEAP_MSCHAPV2;
    }

    esp_err_t err = wifi_service_connect_and_save(&profile);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Configure Wi-Fi: %s", esp_err_to_name(err));
        lv_label_set_text_fmt(wifi_status_label, "Configuration error: %s", esp_err_to_name(err));
        return;
    }
    close_wifi_editor(NULL);
}

static void open_wifi_editor(lv_event_t *event)
{
    const size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (index >= wifi_snapshot.network_count) {
        return;
    }
    selected_network = wifi_snapshot.networks[index];

    wifi_editor = lv_obj_create(wifi_screen);
    lv_obj_set_size(wifi_editor, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_pos(wifi_editor, 0, 0);
    lv_obj_set_style_bg_color(wifi_editor, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(wifi_editor, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_editor, 0, 0);
    lv_obj_set_style_radius(wifi_editor, 0, 0);
    lv_obj_set_style_pad_all(wifi_editor, 0, 0);
    lv_obj_set_scrollable(wifi_editor, false);

    lv_obj_t *cancel = ui_button_create(wifi_editor, LV_SYMBOL_CLOSE, 58, 52);
    lv_obj_set_pos(cancel, 24, 20);
    lv_obj_add_event_cb(cancel, close_wifi_editor, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(wifi_editor);
    lv_label_set_text_fmt(title, "Connect to %s", selected_network.ssid);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_pos(title, 104, 30);

    wifi_keyboard = lv_keyboard_create(wifi_editor);
    lv_obj_set_size(wifi_keyboard, 980, 285);
    lv_obj_align(wifi_keyboard, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_add_event_cb(wifi_keyboard, wifi_keyboard_event, LV_EVENT_ALL, NULL);

    if (selected_network.enterprise) {
        lv_obj_t *method_label = lv_label_create(wifi_editor);
        lv_label_set_text(method_label, "EAP method / phase 2");
        lv_obj_set_style_text_font(method_label, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(method_label, UI_COLOR_MUTED, 0);
        lv_obj_set_pos(method_label, 34, 82);

        wifi_eap_method = lv_dropdown_create(wifi_editor);
        lv_dropdown_set_options(wifi_eap_method, "TTLS / MSCHAPv2\nPEAP / MSCHAPv2");
        lv_obj_set_size(wifi_eap_method, 450, 48);
        lv_obj_set_pos(wifi_eap_method, 30, 104);
        lv_obj_set_style_bg_color(wifi_eap_method, UI_COLOR_SURFACE_ALT, 0);
        lv_obj_set_style_text_color(wifi_eap_method, UI_COLOR_TEXT, 0);
        lv_obj_set_style_border_color(wifi_eap_method, UI_COLOR_ACCENT, LV_STATE_FOCUSED);
        lv_obj_t *method_list = lv_dropdown_get_list(wifi_eap_method);
        lv_obj_set_style_bg_color(method_list, UI_COLOR_SURFACE_ALT, 0);
        lv_obj_set_style_text_color(method_list, UI_COLOR_TEXT, 0);
        lv_obj_set_style_bg_color(method_list, UI_COLOR_ACCENT,
                                  LV_PART_SELECTED | LV_STATE_CHECKED);
        lv_obj_set_style_text_color(method_list, UI_COLOR_BACKGROUND,
                                    LV_PART_SELECTED | LV_STATE_CHECKED);
        if (strcmp(selected_network.ssid, "eduroam") != 0) {
            lv_dropdown_set_selected(wifi_eap_method, 1);
        }
        wifi_identity = ui_field_create(wifi_editor, "Outer identity", 520, 82, 460, false, wifi_keyboard);
        wifi_username = ui_field_create(wifi_editor, "Username", 30, 158, 450, false, wifi_keyboard);
        wifi_password = ui_field_create(wifi_editor, "Password", 520, 158, 290, true, wifi_keyboard);
        wifi_domain = ui_field_create(wifi_editor, "Server domain (certificate check)", 30, 234, 450,
                                      false, wifi_keyboard);
        wifi_editor_error = lv_label_create(wifi_editor);
        lv_label_set_text(wifi_editor_error, "");
        lv_obj_set_style_text_font(wifi_editor_error, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(wifi_editor_error, UI_COLOR_WARN, 0);
        lv_obj_set_pos(wifi_editor_error, 520, 262);
    } else {
        wifi_identity = NULL;
        wifi_username = NULL;
        wifi_eap_method = NULL;
        wifi_password = ui_field_create(wifi_editor, "Password", 30, 104, 680, true, wifi_keyboard);
    }

    lv_obj_t *password_visibility = ui_button_create(wifi_editor, LV_SYMBOL_EYE_OPEN, 58, 48);
    lv_obj_set_pos(password_visibility, selected_network.enterprise ? 830 : 730,
                   selected_network.enterprise ? 180 : 126);
    lv_obj_t *password_visibility_icon = lv_obj_get_child(password_visibility, 0);
    lv_obj_add_event_cb(password_visibility, password_visibility_changed, LV_EVENT_CLICKED,
                        password_visibility_icon);

    lv_obj_t *connect = ui_button_create(wifi_editor, "Connect", 180, 56);
    lv_obj_set_pos(connect, 800, selected_network.enterprise ? 18 : 112);
    lv_obj_add_event_cb(connect, connect_selected_network, LV_EVENT_CLICKED, NULL);

    lv_obj_send_event(wifi_password, LV_EVENT_FOCUSED, NULL);
}
static const char *wifi_state_text(const wifi_service_snapshot_t *snapshot)
{
    switch (snapshot->state) {
    case WIFI_SERVICE_SCANNING:
        return "Scanning nearby 2.4 GHz networks...";
    case WIFI_SERVICE_CONNECTING:
        return "Connecting...";
    case WIFI_SERVICE_CONNECTED:
        return snapshot->ip_address[0] ? snapshot->ip_address : "Connected";
    case WIFI_SERVICE_ERROR:
        return "Connection failed";
    case WIFI_SERVICE_DISCONNECTED:
        return "Disconnected";
    default:
        return "Not configured";
    }
}

static void render_wifi_networks(void)
{
    lv_obj_clean(wifi_network_list);
    for (size_t i = 0; i < wifi_snapshot.network_count; ++i) {
        const wifi_network_t *network = &wifi_snapshot.networks[i];
        lv_obj_t *row = lv_button_create(wifi_network_list);
        lv_obj_set_size(row, LV_PCT(100), 62);
        lv_obj_set_style_bg_color(row, UI_COLOR_SURFACE, 0);
        lv_obj_set_style_bg_color(row, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 14, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, open_wifi_editor, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *ssid = lv_label_create(row);
        lv_label_set_text(ssid, network->ssid);
        lv_obj_align(ssid, LV_ALIGN_LEFT_MID, 4, -10);

        lv_obj_t *details = lv_label_create(row);
        lv_label_set_text_fmt(
            details,
            "%s  |  %d dBm",
            network->enterprise ? "Enterprise" : (network->secured ? "WPA/WPA2" : "Open"),
            network->rssi);
        lv_obj_set_style_text_font(details, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(details, UI_COLOR_MUTED, 0);
        lv_obj_align(details, LV_ALIGN_LEFT_MID, 4, 14);
    }
}


static void wifi_ui_poll(lv_timer_t *timer)
{
    (void)timer;
    wifi_service_get_snapshot(&wifi_snapshot);
    lv_label_set_text(wifi_status_label, wifi_state_text(&wifi_snapshot));
    if (wifi_snapshot.state != rendered_wifi_state || wifi_snapshot.network_count != rendered_network_count) {
        rendered_wifi_state = wifi_snapshot.state;
        rendered_network_count = wifi_snapshot.network_count;
        if (wifi_snapshot.state != WIFI_SERVICE_SCANNING) {
            render_wifi_networks();
        }
    }
}

static void start_scan(lv_event_t *event)
{
    (void)event;
    esp_err_t err = wifi_service_scan();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Start Wi-Fi scan: %s", esp_err_to_name(err));
    }
}

void page_wifi_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "Wi-Fi",
        .action_symbol = LV_SYMBOL_LEFT,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
    });
    wifi_screen = page.screen;
    ui_nav_register(UI_SCREEN_WIFI, wifi_screen, UI_SCREEN_SETTINGS, UI_NAV_AXIS_HORIZONTAL);
    lv_obj_add_event_cb(wifi_screen, start_scan, LV_EVENT_SCREEN_LOAD_START, NULL);

    wifi_status_label = lv_label_create(page.content);
    lv_label_set_text(wifi_status_label, "Not configured");
    lv_obj_set_style_text_color(wifi_status_label, UI_COLOR_MUTED, 0);
    lv_obj_set_style_text_font(wifi_status_label, &lv_font_montserrat_16, 0);
    lv_obj_align(wifi_status_label, LV_ALIGN_TOP_LEFT, 42, 24);

    lv_obj_t *scan = ui_button_create(page.content, LV_SYMBOL_REFRESH "  Scan", 150, 48);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, -42, 8);
    lv_obj_add_event_cb(scan, start_scan, LV_EVENT_CLICKED, NULL);

    wifi_network_list = lv_obj_create(page.content);
    lv_obj_remove_style_all(wifi_network_list);
    lv_obj_set_size(wifi_network_list, 940, UI_CONTENT_HEIGHT - 70);
    lv_obj_align(wifi_network_list, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_flex_flow(wifi_network_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(wifi_network_list, LV_DIR_VER);
    lv_obj_set_style_pad_row(wifi_network_list, 10, 0);

    lv_timer_create(wifi_ui_poll, 400, NULL);
}
