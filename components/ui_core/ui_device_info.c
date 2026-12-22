#include "ui_device_info.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "panel_mqtt.h"
#include "storage_service.h"
#include "ui_status.h"
#include "ui_theme.h"
#include "wifi_service.h"

#define DIALOG_W 900
#define DIALOG_H 480
#define COLUMN_W 400
#define ROW_H 32

typedef enum {
    ROW_WIFI_NAME,
    ROW_WIFI_IP,
    ROW_WIFI_SIGNAL,
    ROW_WIFI_MAC,
    ROW_BROKER,
    ROW_BROKER_STATUS,
    ROW_GATEWAY,
    ROW_FIRMWARE,
    ROW_BUILD,
    ROW_IDF,
    ROW_UPTIME,
    ROW_INTERNAL_RAM,
    ROW_PSRAM,
    ROW_STORAGE,
    ROW_COUNT,
} row_id_t;

static lv_obj_t *overlay;
static lv_timer_t *refresh_timer;
static lv_obj_t *values[ROW_COUNT];

static void set_row(row_id_t row, const char *text, lv_color_t color)
{
    lv_label_set_text(values[row], text);
    lv_obj_set_style_text_color(values[row], color, 0);
}

static void signal_text(const wifi_service_snapshot_t *wifi, char *out, size_t size, lv_color_t *color)
{
    if (!wifi->rssi_valid) {
        snprintf(out, size, "--");
        *color = UI_COLOR_MUTED;
        return;
    }
    const char *quality = wifi->rssi >= -55 ? "Excellent" : wifi->rssi >= -67 ? "Good" :
                          wifi->rssi >= -75 ? "Fair" : "Weak";
    *color = wifi->rssi >= -67 ? UI_COLOR_OK : wifi->rssi >= -75 ? UI_COLOR_WARN : UI_COLOR_BAD;
    snprintf(out, size, "%d dBm  %s", wifi->rssi, quality);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    wifi_service_snapshot_t wifi;
    wifi_service_get_snapshot(&wifi);
    panel_mqtt_state_t mqtt = panel_mqtt_state();
    char text[96];
    ui_level_t level;

    const char *wifi_state = ui_status_wifi(&wifi, &level);
    set_row(ROW_WIFI_NAME, wifi_state, ui_level_color(level));
    set_row(ROW_WIFI_IP, wifi.ip_address[0] ? wifi.ip_address : "--", UI_COLOR_TEXT);
    lv_color_t color;
    signal_text(&wifi, text, sizeof(text), &color);
    set_row(ROW_WIFI_SIGNAL, text, color);
    set_row(ROW_WIFI_MAC, wifi.mac[0] ? wifi.mac : "--", UI_COLOR_TEXT);

    panel_mqtt_get_broker_uri(text, sizeof(text));
    set_row(ROW_BROKER, text[0] ? text : "Not configured", UI_COLOR_TEXT);
    const char *server = ui_status_server(&mqtt, &level);
    const bool encrypted = !strncmp(text, "mqtts://", 8) || !strncmp(text, "wss://", 6);
    set_row(ROW_BROKER_STATUS,
            !mqtt.configured ? server : !mqtt.connected ? "Offline" :
            encrypted ? "Connected, encrypted" : "Connected, NOT encrypted",
            !mqtt.configured ? UI_COLOR_MUTED : !mqtt.connected ? UI_COLOR_BAD :
            encrypted ? UI_COLOR_OK : UI_COLOR_WARN);
    set_row(ROW_GATEWAY, !mqtt.configured || !mqtt.connected ? "--" : mqtt.gateway_online ? "Online" : "Offline",
            mqtt.connected && mqtt.gateway_online ? UI_COLOR_OK :
            mqtt.connected ? UI_COLOR_WARN : UI_COLOR_MUTED);

    const esp_app_desc_t *app = esp_app_get_description();
    set_row(ROW_FIRMWARE, app->version, UI_COLOR_TEXT);
    snprintf(text, sizeof(text), "%s  %s", app->date, app->time);
    set_row(ROW_BUILD, text, UI_COLOR_TEXT);
    set_row(ROW_IDF, esp_get_idf_version(), UI_COLOR_TEXT);

    const int64_t seconds = esp_timer_get_time() / 1000000;
    if (seconds >= 86400) {
        snprintf(text, sizeof(text), "%dd %dh %dm", (int)(seconds / 86400), (int)(seconds % 86400 / 3600),
                 (int)(seconds % 3600 / 60));
    } else {
        snprintf(text, sizeof(text), "%dh %02dm %02ds", (int)(seconds / 3600), (int)(seconds % 3600 / 60),
                 (int)(seconds % 60));
    }
    set_row(ROW_UPTIME, text, UI_COLOR_TEXT);
    snprintf(text, sizeof(text), "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    set_row(ROW_INTERNAL_RAM, text, UI_COLOR_TEXT);
    snprintf(text, sizeof(text), "%.1f MB", heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1048576.0);
    set_row(ROW_PSRAM, text, UI_COLOR_TEXT);
    set_row(ROW_STORAGE, storage_service_is_ready() ? "SD card ready" : "SD card unavailable",
            storage_service_is_ready() ? UI_COLOR_OK : UI_COLOR_MUTED);
}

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
    }
}

static lv_obj_t *add_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, text);
    return label;
}

/* One titled group of label/value rows starting at (x, y); returns the y after the group. */
static int add_group(lv_obj_t *dialog, int x, int y, const char *title, const row_id_t *rows,
                     const char *const *names, unsigned count)
{
    lv_obj_t *heading = add_label(dialog, &lv_font_montserrat_14, UI_COLOR_ACCENT, title);
    lv_obj_set_pos(heading, x, y);
    y += 26;
    for (unsigned i = 0; i < count; ++i) {
        lv_obj_t *name = add_label(dialog, &lv_font_montserrat_16, UI_COLOR_MUTED, names[i]);
        lv_obj_set_pos(name, x, y);
        lv_obj_t *value = add_label(dialog, &lv_font_montserrat_16, UI_COLOR_TEXT, "--");
        lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
        lv_obj_set_width(value, COLUMN_W - 120);
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(value, x + 120, y);
        values[rows[i]] = value;
        y += ROW_H;
    }
    return y + 14;
}

void ui_device_info_open(void)
{
    if (overlay) {
        return;
    }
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

    lv_obj_t *title = add_label(dialog, &lv_font_montserrat_24, UI_COLOR_TEXT, "Device info");
    lv_obj_set_pos(title, 30, 22);

    const int left = 30;
    const int right = DIALOG_W - 30 - COLUMN_W;
    const int top = 74;
    int y = add_group(dialog, left, top, "WI-FI",
                      (const row_id_t[]){ROW_WIFI_NAME, ROW_WIFI_IP, ROW_WIFI_SIGNAL, ROW_WIFI_MAC},
                      (const char *const[]){"Network", "IP address", "Signal", "MAC address"}, 4);
    add_group(dialog, left, y, "SERVER",
              (const row_id_t[]){ROW_BROKER, ROW_BROKER_STATUS, ROW_GATEWAY},
              (const char *const[]){"Broker", "Broker link", "Gateway"}, 3);
    add_group(dialog, right, top, "DEVICE",
              (const row_id_t[]){ROW_FIRMWARE, ROW_BUILD, ROW_IDF, ROW_UPTIME, ROW_INTERNAL_RAM, ROW_PSRAM, ROW_STORAGE},
              (const char *const[]){"Firmware", "Built", "ESP-IDF", "Uptime", "Free RAM", "Free PSRAM", "Storage"}, 7);

    lv_obj_t *close = ui_button_create(dialog, "Close", 150, 50);
    lv_obj_align(close, LV_ALIGN_BOTTOM_RIGHT, -30, -20);
    lv_obj_add_event_cb(close, close_popup, LV_EVENT_CLICKED, close);

    refresh(NULL);
    refresh_timer = lv_timer_create(refresh, 1000, NULL);
}
