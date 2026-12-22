#pragma once

/*
 * Reusable page template.
 *
 *   header  curved line across the top with a centered notch holding the title
 *   content empty area between header and footer; pages populate it
 *   footer  connectivity (left), one action button (center), date/time (right)
 *
 * The footer status is refreshed by one shared timer, so pages never update it.
 * The center action is a single icon button: pages choose its symbol and target,
 * It is always Settings (or Back on the settings page). Movement between pages uses the
 * optional side tabs.
 */

#include "lvgl.h"
#include "ui_theme.h"

#define UI_HEADER_HEIGHT 66
#define UI_FOOTER_HEIGHT 76
#define UI_CONTENT_WIDTH 1024
#define UI_CONTENT_HEIGHT (600 - UI_HEADER_HEIGHT - UI_FOOTER_HEIGHT)

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *content; /* UI_CONTENT_WIDTH x UI_CONTENT_HEIGHT, no padding, not scrollable */
} ui_page_t;

/* Side tab: a lighter tonal tab hugging the left or right screen edge, vertically centered
 * in the content area. Its icon shows the destination page. Pages must keep clear of
 * cards to the notch described below. */
#define UI_SIDE_TAB_WIDTH 44
#define UI_SIDE_TAB_GAP 6 /* background-colored moat between the tab and the cards around it */
#define UI_PAGE_MARGIN 16 /* cards on a tabbed side still start this far from the screen edge */
/* Cards wrap the tab: they run to UI_PAGE_MARGIN and the moat notches their edge (depth
 * 34 px). Content inside a card on that side keeps this extra inset to stay clear of it. */
#define UI_SIDE_TAB_CONTENT_INSET (UI_SIDE_TAB_WIDTH + UI_SIDE_TAB_GAP - UI_PAGE_MARGIN + 20)

/* Left or right padding that keeps content inside a notched card clear of the tab. */
#define UI_TAB_PAD (UI_SIDE_TAB_CONTENT_INSET - UI_PAGE_MARGIN - 8)

typedef struct {
    ui_icon_t icon; /* UI_ICON_NONE = no tab */
    lv_event_cb_t cb;
    void *user_data;
} ui_tab_config_t;

typedef struct {
    ui_tab_config_t left_tab;
    ui_tab_config_t right_tab;
    const char *title;
    const char *action_symbol; /* LV_SYMBOL_* shown on the footer button */
    lv_event_cb_t action_cb;
    void *action_user_data;
} ui_page_config_t;

/** Build a templated screen. Must run with the LVGL lock held. */
ui_page_t ui_template_create(const ui_page_config_t *config);
