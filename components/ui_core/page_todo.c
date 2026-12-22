/*
 * To-do page: Home Assistant to-do lists (via the gateway). Tap an item to complete or reopen it,
 * "Add item" opens a keyboard. The panel never edits the list itself: it sends a command and
 * redraws when the gateway republishes the list, so the screen always shows Home Assistant's
 * state. A tapped row dims until then.
 */
#include "ui_pages.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "panel_mqtt.h"
#include "ui_nav.h"
#include "ui_template.h"
#include "ui_theme.h"

#define CARD_TOP 14
#define HEADER_HEIGHT 70
#define ROW_HEIGHT 52
#define PENDING_TIMEOUT_US 6000000

typedef struct {
    lv_obj_t *row;
    lv_obj_t *check;
    lv_obj_t *mark;
    lv_obj_t *text;
    int64_t pending_since_us; /* 0 = not waiting for the gateway */
} row_t;

static row_t rows[PANEL_TODO_ITEMS];
static panel_todo_list_t shown;       /* what the rows currently display */
static unsigned selected_slot;
static uint32_t drawn_revision;
static unsigned drawn_slot = UINT32_MAX;
static lv_obj_t *list_name;
static lv_obj_t *list_count;
static lv_obj_t *note;
static lv_obj_t *empty;
static lv_obj_t *list;
static lv_obj_t *add_button;

/* Add-item dialog on the top layer, built on first use. */
static lv_obj_t *add_overlay;
static lv_obj_t *add_title;
static lv_obj_t *add_field;
static lv_obj_t *add_error;

static unsigned present_lists(unsigned *first)
{
    unsigned count = 0;
    for (unsigned i = 0; i < PANEL_TODO_LISTS; ++i) {
        panel_todo_list_t item;
        panel_mqtt_get_todo(i, &item);
        if (item.present) {
            if (!count && first) *first = i;
            count++;
        }
    }
    return count;
}

static void next_list(lv_event_t *event)
{
    (void)event;
    for (unsigned step = 1; step <= PANEL_TODO_LISTS; ++step) {
        const unsigned candidate = (selected_slot + step) % PANEL_TODO_LISTS;
        panel_todo_list_t item;
        panel_mqtt_get_todo(candidate, &item);
        if (item.present) {
            selected_slot = candidate;
            return;
        }
    }
}

static void toggle_item(lv_event_t *event)
{
    const unsigned index = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (index >= shown.count || rows[index].pending_since_us) return;
    if (panel_mqtt_send_todo_toggle(selected_slot, shown.items[index].text, !shown.items[index].done)) {
        rows[index].pending_since_us = esp_timer_get_time();
        lv_obj_set_style_opa(rows[index].row, LV_OPA_50, 0);
    } else {
        ui_label_set(note, "Can't reach the gateway - nothing was changed");
    }
}

static void refresh_todo(lv_timer_t *timer)
{
    (void)timer;
    unsigned first = 0;
    const unsigned lists = present_lists(&first);
    panel_todo_list_t list_data;
    panel_mqtt_get_todo(selected_slot, &list_data);
    if (!list_data.present && lists) {
        selected_slot = first;
        panel_mqtt_get_todo(selected_slot, &list_data);
    }
    const panel_mqtt_state_t state = panel_mqtt_state();
    const bool online = state.connected && state.gateway_online;
    const int64_t now = esp_timer_get_time();

    if (drawn_slot != selected_slot || drawn_revision != list_data.revision) {
        if (drawn_slot != selected_slot) lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
        drawn_slot = selected_slot;
        drawn_revision = list_data.revision;
        shown = list_data;
        for (unsigned i = 0; i < PANEL_TODO_ITEMS; ++i) {
            row_t *row = &rows[i];
            row->pending_since_us = 0;
            lv_obj_set_style_opa(row->row, LV_OPA_COVER, 0);
            const bool present = i < list_data.count;
            ui_hidden_set(row->row, !present);
            if (!present) continue;
            const bool done = list_data.items[i].done;
            ui_label_set(row->text, list_data.items[i].text);
            ui_text_color_set(row->text, done ? UI_COLOR_MUTED : UI_COLOR_TEXT);
            lv_obj_set_style_bg_color(row->check, done ? UI_COLOR_OK : UI_COLOR_SURFACE, 0);
            lv_obj_set_style_border_color(row->check, done ? UI_COLOR_OK : UI_COLOR_MUTED, 0);
            ui_hidden_set(row->mark, !done);
        }
        char text[48];
        snprintf(text, sizeof(text), "%u open", (unsigned)list_data.open);
        ui_label_set(list_count, list_data.present ? text : "");
        ui_label_set(list_name, list_data.present ? list_data.name : "To-do");
        ui_label_set(empty, !list_data.present ? "Waiting for data" : "Nothing to do");
        ui_hidden_set(empty, list_data.count > 0);
        ui_label_set(note, ""); /* a new list from the gateway settles any earlier error */
    }
    for (unsigned i = 0; i < shown.count; ++i) { /* give up waiting on a command that never came back */
        if (rows[i].pending_since_us && now - rows[i].pending_since_us > PENDING_TIMEOUT_US) {
            rows[i].pending_since_us = 0;
            lv_obj_set_style_opa(rows[i].row, LV_OPA_COVER, 0);
        }
    }
    if (!online) {
        ui_label_set(note, state.connected ? "Gateway offline - changes unavailable"
                                           : "Broker offline - showing the last list");
    } else if (strncmp(lv_label_get_text(note), "Can't", 5)) { /* keep a send error until the list updates */
        ui_label_set(note, lists > 1 ? "Tap the list name to switch lists" : "");
    }
    ui_text_color_set(note, UI_COLOR_WARN);
    if (lv_obj_is_hidden(add_button) == online) ui_hidden_set(add_button, !online);
}

/* ---- add-item dialog */

static void close_add(void)
{
    lv_obj_set_hidden(add_overlay, true);
}

static void submit_add(void)
{
    const char *text = lv_textarea_get_text(add_field);
    if (!text[0]) return;
    if (panel_mqtt_send_todo_add(selected_slot, text)) {
        close_add();
    } else {
        ui_label_set(add_error, "Can't reach the gateway - nothing was added");
    }
}

static void add_keyboard_event(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY) submit_add();
    else close_add();
}

static void add_cancel_event(lv_event_t *event)
{
    (void)event;
    close_add();
}

static void add_confirm_event(lv_event_t *event)
{
    (void)event;
    submit_add();
}

static void open_add(lv_event_t *event)
{
    (void)event;
    if (!add_overlay) {
        add_overlay = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(add_overlay);
        lv_obj_set_size(add_overlay, 1024, 600);
        lv_obj_set_style_bg_color(add_overlay, UI_COLOR_BACKGROUND, 0);
        lv_obj_set_style_bg_opa(add_overlay, LV_OPA_COVER, 0);
        lv_obj_set_clickable(add_overlay, true);
        lv_obj_set_scrollable(add_overlay, false);

        add_title = ui_label_create(add_overlay, &lv_font_montserrat_24, UI_COLOR_TEXT, "");
        lv_obj_set_pos(add_title, 32, 24);
        add_error = ui_label_create(add_overlay, &lv_font_montserrat_14, UI_COLOR_WARN, "");
        lv_obj_set_pos(add_error, 32, 134);

        lv_obj_t *keyboard = lv_keyboard_create(add_overlay);
        lv_obj_set_size(keyboard, 980, 285);
        lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, -10);
        lv_obj_add_event_cb(keyboard, add_keyboard_event, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(keyboard, add_keyboard_event, LV_EVENT_CANCEL, NULL);

        add_field = lv_textarea_create(add_overlay);
        lv_obj_set_size(add_field, 700, 56);
        lv_obj_set_pos(add_field, 32, 68);
        lv_textarea_set_one_line(add_field, true);
        lv_textarea_set_max_length(add_field, 32);
        lv_textarea_set_placeholder_text(add_field, "New item");
        lv_obj_set_style_bg_color(add_field, UI_COLOR_SURFACE_ALT, 0);
        lv_obj_set_style_border_color(add_field, UI_COLOR_ACCENT, 0);
        lv_obj_set_style_text_color(add_field, UI_COLOR_TEXT, 0);
        lv_obj_set_style_text_font(add_field, &lv_font_montserrat_20, 0);
        lv_keyboard_set_textarea(keyboard, add_field);

        lv_obj_t *add = ui_button_create(add_overlay, "Add", 120, 56);
        lv_obj_set_pos(add, 748, 68);
        lv_obj_add_event_cb(add, add_confirm_event, LV_EVENT_CLICKED, NULL);
        lv_obj_t *cancel = ui_button_create(add_overlay, "Cancel", 120, 56);
        lv_obj_set_pos(cancel, 880, 68);
        lv_obj_add_event_cb(cancel, add_cancel_event, LV_EVENT_CLICKED, NULL);
    }
    char title[48];
    snprintf(title, sizeof(title), "Add to %s", shown.present ? shown.name : "list");
    ui_label_set(add_title, title);
    ui_label_set(add_error, "");
    lv_textarea_set_text(add_field, "");
    lv_obj_set_hidden(add_overlay, false);
}

/* ---- construction */

static void build_rows(lv_obj_t *parent, int left, int width)
{
    for (unsigned i = 0; i < PANEL_TODO_ITEMS; ++i) {
        row_t *row = &rows[i];
        row->row = lv_obj_create(parent);
        lv_obj_remove_style_all(row->row);
        lv_obj_set_size(row->row, width, ROW_HEIGHT);
        lv_obj_set_pos(row->row, 0, (int)i * ROW_HEIGHT);
        lv_obj_set_clickable(row->row, true);
        lv_obj_set_scrollable(row->row, false);
        lv_obj_set_style_bg_color(row->row, UI_COLOR_SURFACE_ALT, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row->row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(row->row, 1, 0);
        lv_obj_set_style_border_side(row->row, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_color(row->row, UI_COLOR_BORDER, 0);
        lv_obj_add_event_cb(row->row, toggle_item, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        row->check = lv_obj_create(row->row);
        lv_obj_remove_style_all(row->check);
        lv_obj_set_size(row->check, 28, 28);
        lv_obj_set_pos(row->check, left, (ROW_HEIGHT - 28) / 2);
        lv_obj_set_style_radius(row->check, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(row->check, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row->check, 2, 0);
        lv_obj_set_clickable(row->check, false);
        row->mark = ui_label_create(row->check, &lv_font_montserrat_14, UI_COLOR_BACKGROUND, LV_SYMBOL_OK);
        lv_obj_center(row->mark);
        row->text = ui_label_create(row->row, &lv_font_montserrat_20, UI_COLOR_TEXT, "");
        lv_obj_set_width(row->text, width - left - 52);
        lv_label_set_long_mode(row->text, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(row->text, left + 44, (ROW_HEIGHT - 24) / 2);
        ui_hidden_set(row->row, true);
    }
}

void page_todo_create(void)
{
    ui_page_t page = ui_template_create(&(ui_page_config_t){
        .title = "To-do",
        .action_symbol = LV_SYMBOL_SETTINGS,
        .action_cb = ui_nav_event_open,
        .action_user_data = (void *)(uintptr_t)UI_SCREEN_SETTINGS,
        .left_tab = {UI_ICON_ENERGY, ui_nav_event_open, (void *)(uintptr_t)UI_SCREEN_ENERGY},
    });
    ui_nav_register(UI_SCREEN_TODO, page.screen, UI_SCREEN_ENERGY, UI_NAV_AXIS_HORIZONTAL);

    const int width = UI_CONTENT_WIDTH - 2 * UI_PAGE_MARGIN;
    const int height = UI_CONTENT_HEIGHT - 2 * CARD_TOP;
    lv_obj_t *card = ui_card_create(page.content);
    lv_obj_set_pos(card, UI_PAGE_MARGIN, CARD_TOP);
    lv_obj_set_size(card, width, height);

    const int left = 24 + UI_TAB_PAD;
    list_name = ui_label_create(card, &lv_font_montserrat_24, UI_COLOR_TEXT, "To-do");
    lv_obj_set_pos(list_name, left, 14);
    lv_obj_set_clickable(list_name, true);
    lv_obj_add_event_cb(list_name, next_list, LV_EVENT_CLICKED, NULL);
    list_count = ui_label_create(card, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_set_pos(list_count, left, 46);
    note = ui_label_create(card, &lv_font_montserrat_14, UI_COLOR_WARN, "");
    lv_obj_set_width(note, 440);
    lv_label_set_long_mode(note, LV_LABEL_LONG_DOT);
    lv_obj_set_pos(note, left + 140, 46);

    add_button = ui_button_create(card, LV_SYMBOL_PLUS "  Add item", 170, 46);
    lv_obj_set_pos(add_button, width - 24 - 170, 12);
    lv_obj_add_event_cb(add_button, open_add, LV_EVENT_CLICKED, NULL);

    lv_obj_t *divider = lv_obj_create(card);
    lv_obj_remove_style_all(divider);
    lv_obj_set_size(divider, width - 2 * 24, 1);
    lv_obj_set_pos(divider, 24, HEADER_HEIGHT);
    lv_obj_set_style_bg_color(divider, UI_COLOR_BORDER, 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    lv_obj_set_clickable(divider, false);

    list = lv_obj_create(card);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, width - 2 * 24, height - HEADER_HEIGHT - 8);
    lv_obj_set_pos(list, 24, HEADER_HEIGHT + 4);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    build_rows(list, left - 24, width - 2 * 24);
    empty = ui_label_create(card, &lv_font_montserrat_20, UI_COLOR_MUTED, "Waiting for data");
    lv_obj_set_pos(empty, left, HEADER_HEIGHT + 30);

    refresh_todo(NULL);
    lv_timer_create(refresh_todo, 500, NULL);
}
