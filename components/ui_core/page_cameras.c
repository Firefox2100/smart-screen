#include "ui_pages.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_random.h"
#include "panel_mqtt.h"
#include "ui_nav.h"
#include "storage_service.h"
#include "ui_template.h"
#include "ui_theme.h"

#define CAMERA_COUNT 4
#define GRID_MARGIN 14
#define GRID_GAP 14
#define DETAIL_PREVIEW_WIDTH 712
#define DETAIL_PANEL_WIDTH 258

/* LVGL 9 currently exposes this cache invalidation symbol from its implementation. */
extern void lv_image_cache_drop(const void *src);

typedef struct {
    const char *name;
    const char *model;
    bool configured;
} camera_slot_t;

static const camera_slot_t camera_slots[CAMERA_COUNT] = {
    {.name = "Front Door", .model = "Tapo C425", .configured = true},
    {.name = "Camera 2", .model = "", .configured = false},
    {.name = "Camera 3", .model = "", .configured = false},
    {.name = "Camera 4", .model = "", .configured = false},
};

static unsigned selected_camera;
static lv_obj_t *detail_name;
static lv_obj_t *detail_model;
static lv_obj_t *detail_metrics;
static lv_obj_t *detail_status;
static lv_obj_t *detail_message;
static lv_obj_t *detail_placeholder;
static lv_obj_t *detail_image;
static lv_obj_t *capture_button;
static lv_obj_t *privacy_button;
static lv_obj_t *camera_tile_image;
static lv_obj_t *camera_tile_message;
static lv_obj_t *detail_title;
static lv_obj_t *grid_screen;
static lv_obj_t *detail_screen;
static lv_timer_t *image_sync_timer;
static bool grid_image_attached;
static bool detail_image_attached;
static char displayed_capture_id[17];
static char displayed_image_path[96];

/* Images are decoded lazily: a decode takes a noticeable moment, and it also runs whenever a
 * page snapshot is rendered for a slide. So a page's image is attached only while that page is
 * the active screen, shortly after it has been painted, and detached when it is left. Slides
 * and snapshots therefore show the placeholder and stay fast. The decoded image lives in
 * LVGL's image cache (CONFIG_LV_CACHE_DEF_SIZE), shared by the grid tile and the detail view,
 * so returning to a page does not decode again. */
static void attach_image(lv_obj_t *image, bool *attached, bool show)
{
    if (show && !*attached) {
        lv_image_set_src(image, displayed_image_path);
        *attached = true;
    } else if (!show && *attached) {
        lv_image_set_src(image, NULL);
        *attached = false;
    }
    lv_obj_set_hidden(image, !show);
}

static void sync_images(void)
{
    lv_obj_t *active = lv_screen_active();
    const bool have = displayed_image_path[0] != '\0';
    const bool grid_on = have && active == grid_screen;
    const bool detail_on = have && active == detail_screen;
    attach_image(camera_tile_image, &grid_image_attached, grid_on);
    lv_obj_set_hidden(camera_tile_message, grid_on);
    attach_image(detail_image, &detail_image_attached, detail_on);
    lv_obj_set_hidden(detail_placeholder, detail_on);
    lv_obj_set_hidden(detail_message, detail_on);
    lv_obj_set_hidden(detail_title, detail_on); /* the "Still image" caption is only for the placeholder */
}

static void deferred_sync(lv_timer_t *timer)
{
    (void)timer;
    image_sync_timer = NULL; /* one-shot: LVGL deletes it after this run */
    sync_images();
}

static void page_loaded(lv_event_t *event)
{
    (void)event;
    if (!image_sync_timer) { /* let the page paint first, then decode */
        image_sync_timer = lv_timer_create(deferred_sync, 60, NULL);
        lv_timer_set_repeat_count(image_sync_timer, 1);
    }
}

static void page_unloaded(lv_event_t *event)
{
    (void)event;
    sync_images();
}

static lv_obj_t *create_label(lv_obj_t *parent, const lv_font_t *font,
                              lv_color_t color, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, text);
    lv_obj_set_clickable(label, false);
    return label;
}

static void update_detail(void)
{
    const camera_slot_t *camera = &camera_slots[selected_camera];
    panel_mqtt_state_t mqtt = panel_mqtt_state();
    lv_label_set_text(detail_name, camera->name);
    lv_label_set_text(detail_model, camera->configured ? camera->model : "No camera assigned");
    char battery[16], signal[20], metrics[112];
    if (mqtt.camera.battery_available) {
        snprintf(battery, sizeof(battery), "%d%%", mqtt.camera.battery_percent);
    } else {
        strlcpy(battery, "unavailable", sizeof(battery));
    }
    if (mqtt.camera.signal_available) {
        snprintf(signal, sizeof(signal), "%d dBm", mqtt.camera.rssi_dbm);
    } else {
        strlcpy(signal, "unavailable", sizeof(signal));
    }
    snprintf(metrics, sizeof(metrics), "%s\nBattery %s  |  Signal %s",
             !camera->configured ? "No camera assigned" :
                 (mqtt.camera.ip[0] ? mqtt.camera.ip : "IP unavailable"),
             camera->configured ? battery : "--", camera->configured ? signal : "--");
    lv_label_set_text(detail_metrics, metrics);
    const bool busy = mqtt.camera.status == PANEL_CAMERA_QUEUED ||
                      mqtt.camera.status == PANEL_CAMERA_CAPTURING ||
                      mqtt.camera.status == PANEL_CAMERA_RECEIVING;
    const bool privacy_pending = mqtt.camera.privacy_request_id != 0 &&
                                 mqtt.camera.privacy_request_id != mqtt.camera.privacy_response_id;
    if (!camera->configured) {
        lv_label_set_text(detail_status, "Empty slot");
        lv_label_set_text(detail_message, "This camera slot is empty.");
    } else if (privacy_pending) {
        lv_label_set_text(detail_status, "Updating privacy mode");
        lv_label_set_text(detail_message, "Waiting for Home Assistant to confirm the camera setting.");
    } else if (!mqtt.camera.privacy_available) {
        lv_label_set_text(detail_status, "Privacy state unavailable");
        lv_label_set_text(detail_message, "Camera controls are unavailable until Home Assistant reports its state.");
    } else if (mqtt.camera.privacy_request_id != 0 &&
               mqtt.camera.privacy_request_id == mqtt.camera.privacy_response_id &&
               !mqtt.camera.privacy_response_confirmed) {
        lv_label_set_text(detail_status, "Privacy change failed");
        lv_label_set_text(detail_message, "Home Assistant did not confirm the requested privacy setting.");
    } else if (mqtt.camera.privacy_enabled) {
        lv_label_set_text(detail_status, "Privacy mode is on");
        lv_label_set_text(detail_message, "New captures are disabled while privacy mode is on.");
    } else if (!storage_service_is_ready()) {
        lv_label_set_text(detail_status, "SD card unavailable");
        lv_label_set_text(detail_message, "Insert a supported FAT32 card to save camera images.");
    } else if (busy && mqtt.camera.status == PANEL_CAMERA_QUEUED) {
        lv_label_set_text(detail_status, "Snapshot request queued");
        lv_label_set_text(detail_message, "Waiting for the gateway to contact the camera.");
    } else if (busy && mqtt.camera.status == PANEL_CAMERA_CAPTURING) {
        lv_label_set_text(detail_status, "Requesting a still image");
        lv_label_set_text(detail_message, "The battery camera may take a few seconds to wake.");
    } else if (busy) {
        lv_label_set_text(detail_status, "Saving snapshot to SD card");
        lv_label_set_text(detail_message, "Receiving the compressed still image.");
    } else if (mqtt.camera.status == PANEL_CAMERA_FAILED) {
        lv_label_set_text(detail_status, "Snapshot failed");
        lv_label_set_text_fmt(detail_message, "Gateway response: %s", mqtt.camera.error);
    } else if (displayed_capture_id[0]) {
        lv_label_set_text(detail_status, "Latest snapshot saved");
        lv_label_set_text_fmt(detail_message, "Captured %s", displayed_capture_id);
    } else {
        lv_label_set_text(detail_status, "Ready for a still capture");
        lv_label_set_text(detail_message, "Snapshots are stored on the card under /cameras/snapshots.");
    }
    const bool can_capture = camera->configured && storage_service_is_ready() &&
                             mqtt.connected && mqtt.gateway_online && !busy &&
                             mqtt.camera.privacy_available && !mqtt.camera.privacy_enabled && !privacy_pending;
    if (can_capture) {
        lv_obj_remove_state(capture_button, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(capture_button, LV_STATE_DISABLED);
    }
    const bool can_toggle_privacy = camera->configured && mqtt.connected && mqtt.gateway_online &&
                                    mqtt.camera.privacy_available && !privacy_pending;
    if (can_toggle_privacy) {
        lv_obj_remove_state(privacy_button, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(privacy_button, LV_STATE_DISABLED);
    }
    lv_obj_t *privacy_icon = lv_obj_get_child(privacy_button, 0);
    lv_label_set_text(privacy_icon, mqtt.camera.privacy_enabled ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
}

static void show_capture_image(const char *capture_id)
{
    if (!capture_id || strlen(capture_id) != 16 || !strcmp(displayed_capture_id, capture_id)) {
        return;
    }
    /* Detach before dropping the cache entry the images may be holding. */
    const bool was_visible = detail_image_attached || grid_image_attached;
    attach_image(detail_image, &detail_image_attached, false);
    attach_image(camera_tile_image, &grid_image_attached, false);
    if (displayed_image_path[0]) {
        lv_image_cache_drop(displayed_image_path);
    }
    snprintf(displayed_capture_id, sizeof(displayed_capture_id), "%s", capture_id);
    snprintf(displayed_image_path, sizeof(displayed_image_path),
             "S:/cameras/snapshots/front-door/%s.jpg", capture_id);
    if (was_visible) {
        page_loaded(NULL); /* a page is showing: decode the new image after the next paint */
    }
}

static void update_camera_page(lv_timer_t *timer)
{
    (void)timer;
    panel_mqtt_state_t mqtt = panel_mqtt_state();
    if (mqtt.camera.status == PANEL_CAMERA_SAVED && mqtt.camera.capture_id[0]) {
        show_capture_image(mqtt.camera.capture_id);
    } else if (!displayed_capture_id[0]) {
        char capture_id[17];
        if (storage_snapshot_latest("front-door", capture_id)) {
            show_capture_image(capture_id);
        }
    }
    update_detail();
}

static void request_snapshot(lv_event_t *event)
{
    (void)event;
    uint32_t request_id;
    do {
        request_id = esp_random();
    } while (!request_id);
    panel_mqtt_request_camera_snapshot(request_id);
    update_detail();
}

static void toggle_privacy(lv_event_t *event)
{
    (void)event;
    panel_mqtt_state_t mqtt = panel_mqtt_state();
    uint32_t request_id;
    do {
        request_id = esp_random();
    } while (!request_id);
    if (!panel_mqtt_set_camera_privacy(request_id, !mqtt.camera.privacy_enabled)) {
        lv_label_set_text(detail_status, "Privacy command unavailable");
        lv_label_set_text(detail_message, "Check the gateway connection and camera privacy state.");
        return;
    }
    update_detail();
}

static void open_detail(lv_event_t *event)
{
    selected_camera = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (selected_camera >= CAMERA_COUNT) {
        selected_camera = 0;
    }
    update_detail();
    ui_nav_open(UI_SCREEN_CAMERA_DETAIL);
}

static void create_camera_tile(lv_obj_t *parent, unsigned index, int x, int y, int width, int height, int pad_left, int pad_right)
{
    const camera_slot_t *camera = &camera_slots[index];
    const lv_color_t status_color = camera->configured ? UI_COLOR_MUTED : UI_COLOR_BORDER;
    lv_obj_t *tile = lv_button_create(parent);
    lv_obj_set_pos(tile, x, y);
    lv_obj_set_size(tile, width, height);
    lv_obj_set_style_radius(tile, 18, 0);
    lv_obj_set_style_bg_color(tile, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_color(tile, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, UI_COLOR_BORDER, 0);
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_add_event_cb(tile, open_detail, LV_EVENT_CLICKED, (void *)(uintptr_t)index);

    /* Still-image area: inset, with the camera glyph standing in until a snapshot arrives. */
    const int inset = 10;
    const int footer_h = 56;
    lv_obj_t *preview = lv_obj_create(tile);
    lv_obj_remove_style_all(preview);
    lv_obj_set_pos(preview, inset + pad_left, inset);
    lv_obj_set_size(preview, width - 2 * inset - 2 - pad_left - pad_right, height - footer_h - inset - 2);
    lv_obj_set_style_radius(preview, 12, 0);
    lv_obj_set_style_bg_color(preview, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(preview, LV_OPA_COVER, 0);
    lv_obj_set_clickable(preview, false);
    lv_obj_set_scrollable(preview, false);

    lv_obj_t *icon = ui_icon_create(preview, UI_ICON_CAMERA, 56, status_color, UI_COLOR_BACKGROUND);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -14);
    lv_obj_t *message = create_label(preview, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                     camera->configured ? "No still image yet" : "Not configured");
    lv_obj_align(message, LV_ALIGN_CENTER, 0, 34);
    if (index == 0) {
        camera_tile_message = message;
        camera_tile_image = lv_image_create(preview);
        lv_image_set_scale(camera_tile_image, 160);
        lv_obj_center(camera_tile_image);
        lv_obj_set_hidden(camera_tile_image, true);
        lv_obj_set_clickable(camera_tile_image, false);
    }

    lv_obj_t *name = create_label(tile, &lv_font_montserrat_20,
                                  camera->configured ? UI_COLOR_TEXT : UI_COLOR_MUTED, camera->name);
    lv_obj_align(name, LV_ALIGN_BOTTOM_LEFT, 20 + pad_left, -28);
    lv_obj_t *model = create_label(tile, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                   camera->configured ? camera->model : "Empty slot");
    lv_obj_align(model, LV_ALIGN_BOTTOM_LEFT, 20 + pad_left, -9);

    lv_obj_t *dot = lv_obj_create(tile);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, camera->configured ? UI_COLOR_WARN : status_color, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_clickable(dot, false);
    lv_obj_align(dot, LV_ALIGN_BOTTOM_RIGHT, -20, -22);
}

static void build_grid(lv_obj_t *content)
{
    /* Tiles run to the margins; the left column is notched around the Home tab, so its
     * contents are inset. */
    const int left = UI_PAGE_MARGIN;
    const int right = UI_PAGE_MARGIN;
    const int tile_width = (UI_CONTENT_WIDTH - left - right - GRID_GAP) / 2;
    const int tile_height = (UI_CONTENT_HEIGHT - 2 * GRID_MARGIN - GRID_GAP) / 2;
    for (unsigned i = 0; i < CAMERA_COUNT; ++i) {
        int column = (int)(i % 2);
        int row = (int)(i / 2);
        int x = left + column * (tile_width + GRID_GAP);
        int y = GRID_MARGIN + row * (tile_height + GRID_GAP);
        create_camera_tile(content, i, x, y, tile_width, tile_height,
                           0, column == 0 ? 0 : UI_SIDE_TAB_CONTENT_INSET - 20);
    }
}

static void build_detail(lv_obj_t *content)
{
    lv_obj_t *preview = ui_card_create(content);
    lv_obj_set_pos(preview, UI_PAGE_MARGIN, 18);
    lv_obj_set_size(preview, DETAIL_PREVIEW_WIDTH, UI_CONTENT_HEIGHT - 36);
    lv_obj_set_scrollable(preview, false);

    detail_title = create_label(preview, &lv_font_montserrat_20,
                                           UI_COLOR_TEXT, "Still image");
    lv_obj_set_pos(detail_title, 20, 18);
    lv_obj_t *placeholder = ui_icon_create(preview, UI_ICON_CAMERA, 72, UI_COLOR_BORDER, UI_COLOR_SURFACE);
    lv_obj_align(placeholder, LV_ALIGN_CENTER, 0, -40);
    detail_placeholder = placeholder;
    detail_image = lv_image_create(preview);
    lv_image_set_scale(detail_image, 256);
    lv_obj_center(detail_image);
    lv_obj_set_hidden(detail_image, true);
    lv_obj_set_clickable(detail_image, false);
    detail_message = create_label(preview, &lv_font_montserrat_20,
                                  UI_COLOR_MUTED, "No still image has reached the panel yet.");
    lv_obj_set_width(detail_message, DETAIL_PREVIEW_WIDTH - 56);
    lv_obj_set_style_text_align(detail_message, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(detail_message, LV_ALIGN_CENTER, 0, 44);

    lv_obj_t *info = ui_card_create(content);
    lv_obj_set_pos(info, UI_PAGE_MARGIN + DETAIL_PREVIEW_WIDTH + 16, 18);
    lv_obj_set_size(info, DETAIL_PANEL_WIDTH, UI_CONTENT_HEIGHT - 36);
    lv_obj_set_scrollable(info, false);

    detail_name = create_label(info, &lv_font_montserrat_24, UI_COLOR_TEXT, "Front Door");
    lv_obj_set_width(detail_name, DETAIL_PANEL_WIDTH - 36);
    lv_obj_set_pos(detail_name, 18, 20);
    detail_model = create_label(info, &lv_font_montserrat_16, UI_COLOR_MUTED, "Tapo C425");
    lv_obj_set_width(detail_model, DETAIL_PANEL_WIDTH - 36);
    lv_obj_set_pos(detail_model, 18, 62);
    detail_metrics = create_label(info, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                  "IP unavailable\nBattery unavailable  |  Signal unavailable");
    lv_obj_set_width(detail_metrics, DETAIL_PANEL_WIDTH - 36);
    lv_label_set_long_mode(detail_metrics, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(detail_metrics, 18, 94);
    detail_status = create_label(info, &lv_font_montserrat_16, UI_COLOR_WARN,
                                 "Snapshot feed not connected");
    lv_label_set_long_mode(detail_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(detail_status, DETAIL_PANEL_WIDTH - 36);
    lv_obj_set_pos(detail_status, 18, 142);

    capture_button = ui_button_create(info, "", 104, 54);
    lv_obj_set_pos(capture_button, 18, 204);
    lv_obj_add_event_cb(capture_button, request_snapshot, LV_EVENT_CLICKED, NULL);
    lv_obj_delete(lv_obj_get_child(capture_button, 0));
    lv_obj_t *capture_icon = ui_icon_create(capture_button, UI_ICON_CAMERA, 30,
                                            UI_COLOR_TEXT, UI_COLOR_SURFACE_ALT);
    lv_obj_center(capture_icon);
    privacy_button = ui_button_create(info, LV_SYMBOL_EYE_OPEN, 104, 54);
    lv_obj_set_pos(privacy_button, 136, 204);
    lv_obj_add_event_cb(privacy_button, toggle_privacy, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_text_font(lv_obj_get_child(privacy_button, 0), &lv_font_montserrat_24, 0);

    lv_obj_t *note = create_label(info, &lv_font_montserrat_14, UI_COLOR_MUTED,
                                  "On-demand still images only. Live video is not sent to the panel.");
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(note, DETAIL_PANEL_WIDTH - 36);
    lv_obj_set_pos(note, 18, 270);
}

void page_cameras_create(void)
{
    /* The footer button is always Settings; the side tab walks back to Home. */
    ui_page_t grid = ui_template_create(&(ui_page_config_t){
        .title = "Cameras",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .right_tab = {UI_ICON_HOME, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_HOME},
    });
    grid_screen = grid.screen;
    ui_nav_register(UI_SCREEN_CAMERAS, grid.screen, UI_SCREEN_HOME, UI_NAV_AXIS_HORIZONTAL_LEFT);
    build_grid(grid.content);

    ui_page_t detail = ui_template_create(&(ui_page_config_t){
        .title = "Camera detail",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_CAMERA_RECORDER, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_CAMERAS},
    });
    detail_screen = detail.screen;
    ui_nav_register(UI_SCREEN_CAMERA_DETAIL, detail.screen, UI_SCREEN_CAMERAS,
                    UI_NAV_AXIS_HORIZONTAL);
    build_detail(detail.content);
    lv_obj_t *screens[] = {grid_screen, detail_screen};
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_add_event_cb(screens[i], page_loaded, LV_EVENT_SCREEN_LOADED, NULL);
        lv_obj_add_event_cb(screens[i], page_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);
    }
    update_detail();
    lv_timer_create(update_camera_page, 500, NULL);
}
