#pragma once

/*
 * Dark theme: palette, LVGL theme installation, and shared widget helpers.
 * All UI code takes colors from here so the look can change in one place.
 */

#include "lvgl.h"

#define UI_COLOR_BACKGROUND lv_color_hex(0x090d15)
#define UI_COLOR_SURFACE lv_color_hex(0x121926)
#define UI_COLOR_SURFACE_ALT lv_color_hex(0x1b2538)
#define UI_COLOR_BORDER lv_color_hex(0x27334a)
#define UI_COLOR_ACCENT lv_color_hex(0x4cb4ff)
/* Tonal accent surface (Material "primary container") and the icon color drawn on it. */
#define UI_COLOR_ACCENT_SURFACE lv_color_hex(0x24527f)
#define UI_COLOR_ON_ACCENT_SURFACE lv_color_hex(0xd6ecff)
#define UI_COLOR_TEXT lv_color_hex(0xeaf0f8)
#define UI_COLOR_MUTED lv_color_hex(0x8895ab)
#define UI_COLOR_OK lv_color_hex(0x3ddc97)
#define UI_COLOR_WARN lv_color_hex(0xffb454)
#define UI_COLOR_BAD lv_color_hex(0xff6b6b)
#define UI_COLOR_HEAT lv_color_hex(0xff8a4c)

/** Install the dark LVGL theme on the default display. Call before creating pages. */
void ui_theme_init(void);

/** Apply the page background, text color, and default font to a screen or overlay. */
void ui_style_screen(lv_obj_t *screen);

/** Rounded dark button with an accent pressed state. */
lv_obj_t *ui_button_create(lv_obj_t *parent, const char *text, int width, int height);

typedef enum {
    UI_ICON_NONE = 0,
    UI_ICON_CAMERA, /* drawn from shapes: LVGL has no still-camera glyph */
    UI_ICON_CAMERA_RECORDER, /* drawn from shapes: LVGL's video symbol is a film glyph */
    UI_ICON_DEVICES,
    UI_ICON_HOME,
    UI_ICON_SETTINGS,
    UI_ICON_BACK,
    UI_ICON_ENERGY,
    UI_ICON_TODO,
} ui_icon_t;

/** Square icon of @p size px in @p color. @p cutout must match the color behind it (the camera lens is a hole). */
lv_obj_t *ui_icon_create(lv_obj_t *parent, ui_icon_t icon, int size, lv_color_t color, lv_color_t cutout);

/** Label with a font and color; not clickable, so touches reach the widget behind it. */
lv_obj_t *ui_label_create(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text);
/* Setters that skip unchanged values, so a periodic refresh repaints nothing when nothing changed. */
void ui_label_set(lv_obj_t *label, const char *text);
void ui_text_color_set(lv_obj_t *object, lv_color_t color);
void ui_hidden_set(lv_obj_t *object, bool hidden);

/** Elevated rounded surface for grouped content. */
lv_obj_t *ui_card_create(lv_obj_t *parent);

/** Muted caption label above a one-line text field; the field takes focus via @p keyboard. */
lv_obj_t *ui_field_create(lv_obj_t *parent, const char *label_text, int x, int y, int width,
                          bool password, lv_obj_t *keyboard);
