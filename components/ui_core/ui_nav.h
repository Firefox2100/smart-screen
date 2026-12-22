#pragma once

/*
 * Screen registry and navigation. Pages register their screen once at creation;
 * other pages navigate by id without referencing each other's objects.
 *
 * Screens form a tree. Moving to a child slides the new screen in along that
 * child's axis (vertical: up from the bottom; horizontal: in from the right; horizontal-left: in from the left);
 * moving back to the parent reverses it.
 *
 * Slides move cached snapshots of the two pages, not the live widgets, so the
 * motion costs one image blit per frame instead of a full widget re-render.
 * Two snapshots are cached (least recently used evicted). A page's snapshot shows
 * whatever it displayed when it was taken, so values may look stale mid-slide; live
 * values appear when the slide ends. Pages worth having ready should be prewarmed.
 * Overlay pages (Settings) are reachable from any page, slide in along their own axis, and
 * ui_nav_back() returns to whichever page opened them.
 *
 * If a snapshot cannot be allocated the transition falls back to an ordinary
 * LVGL screen-load animation.
 */

#include "lvgl.h"

typedef enum {
    UI_SCREEN_HOME = 0,
    UI_SCREEN_DEVICES,
    UI_SCREEN_SETTINGS,
    UI_SCREEN_WIFI,
    UI_SCREEN_CAMERAS,
    UI_SCREEN_CAMERA_DETAIL,
    UI_SCREEN_DEVICE_DETAIL,
    UI_SCREEN_ENERGY,
    UI_SCREEN_TODO,
    UI_SCREEN_COUNT,
} ui_screen_id_t;

typedef enum {
    UI_NAV_AXIS_VERTICAL,
    UI_NAV_AXIS_HORIZONTAL,      /* child enters from the right */
    UI_NAV_AXIS_HORIZONTAL_LEFT, /* child enters from the left */
} ui_nav_axis_t;

/** Register a screen. @p parent is the screen "behind" it; @p axis is the slide axis used between them. */
void ui_nav_register(ui_screen_id_t id, lv_obj_t *screen, ui_screen_id_t parent, ui_nav_axis_t axis);
/** Register an overlay screen: openable from anywhere, closed with ui_nav_back(). */
void ui_nav_register_overlay(ui_screen_id_t id, lv_obj_t *screen, ui_nav_axis_t axis);
void ui_nav_open(ui_screen_id_t id);
/** Leave the active overlay for the page that opened it (Home if none is recorded). */
void ui_nav_back(void);

/** Render a page's snapshot ahead of time (e.g. at boot, while it still shows placeholders).
 *  Call from the LVGL task (a timer), not a small-stack task: rendering recurses through the widget tree. */
void ui_nav_prewarm(ui_screen_id_t id);

/** Event callback: user data is the target ui_screen_id_t cast through uintptr_t. */
void ui_nav_event_open(lv_event_t *event);
/** Event callback for ui_nav_back(). */
void ui_nav_event_back(lv_event_t *event);
