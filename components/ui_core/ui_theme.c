#include "ui_theme.h"

#include <string.h>

void ui_theme_init(void)
{
    lv_display_t *display = lv_display_get_default();
    lv_theme_t *theme = lv_theme_default_init(display, UI_COLOR_ACCENT, UI_COLOR_SURFACE_ALT,
                                              true, &lv_font_montserrat_20);
    lv_display_set_theme(display, theme);
}

void ui_style_screen(lv_obj_t *screen)
{
    lv_obj_set_style_bg_color(screen, UI_COLOR_BACKGROUND, 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(screen, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_font(screen, &lv_font_montserrat_20, 0);
}

lv_obj_t *ui_button_create(lv_obj_t *parent, const char *text, int width, int height)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_radius(button, 16, 0);
    lv_obj_set_style_bg_color(button, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_bg_color(button, UI_COLOR_ACCENT, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, UI_COLOR_BORDER, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);

    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, UI_COLOR_TEXT, 0);
    lv_obj_center(label);
    return button;
}

lv_obj_t *ui_label_create(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_clickable(label, false);
    return label;
}

void ui_label_set(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

void ui_text_color_set(lv_obj_t *object, lv_color_t color)
{
    if (lv_color_to_u32(lv_obj_get_style_text_color(object, LV_PART_MAIN)) != lv_color_to_u32(color)) {
        lv_obj_set_style_text_color(object, color, 0);
    }
}

void ui_hidden_set(lv_obj_t *object, bool hidden)
{
    if (lv_obj_is_hidden(object) != hidden) lv_obj_set_hidden(object, hidden);
}

lv_obj_t *ui_card_create(lv_obj_t *parent)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_style_bg_color(card, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, UI_COLOR_BORDER, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_scrollable(card, false);
    return card;
}

static void field_focused(lv_event_t *event)
{
    lv_obj_t *keyboard = lv_event_get_user_data(event);
    lv_obj_set_hidden(keyboard, false);
    lv_keyboard_set_textarea(keyboard, lv_event_get_target_obj(event));
}

lv_obj_t *ui_field_create(lv_obj_t *parent, const char *label_text, int x, int y, int width,
                          bool password, lv_obj_t *keyboard)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, label_text);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_MUTED, 0);
    lv_obj_set_pos(label, x + 4, y);

    lv_obj_t *field = lv_textarea_create(parent);
    lv_obj_set_size(field, width, 48);
    lv_obj_set_pos(field, x, y + 22);
    lv_textarea_set_one_line(field, true);
    lv_textarea_set_password_mode(field, password);
    lv_obj_set_style_bg_color(field, UI_COLOR_SURFACE_ALT, 0);
    lv_obj_set_style_border_color(field, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_color(field, UI_COLOR_ACCENT, LV_STATE_FOCUSED);
    lv_obj_set_style_text_color(field, UI_COLOR_TEXT, 0);
    lv_obj_add_event_cb(field, field_focused, LV_EVENT_FOCUSED, keyboard);
    lv_obj_add_event_cb(field, field_focused, LV_EVENT_CLICKED, keyboard);
    return field;
}

static lv_obj_t *icon_shape(lv_obj_t *parent, lv_color_t color, int x, int y, int w, int h, int radius)
{
    lv_obj_t *shape = lv_obj_create(parent);
    lv_obj_remove_style_all(shape);
    lv_obj_set_pos(shape, x, y);
    lv_obj_set_size(shape, w, h);
    lv_obj_set_style_radius(shape, radius, 0);
    lv_obj_set_style_bg_color(shape, color, 0);
    lv_obj_set_style_bg_opa(shape, LV_OPA_COVER, 0);
    lv_obj_set_clickable(shape, false);
    lv_obj_set_scrollable(shape, false);
    return shape;
}

/* Flared wedge edges of the camcorder icon (see ui_icon_create). */
static void recorder_wedge_draw(lv_event_t *event)
{
    lv_obj_t *box = lv_event_get_target_obj(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(box, &area);
    const int size = lv_obj_get_width(box);
    const int ox = area.x1;
    const int oy = area.y1;
#define G(v) ((v) * size / 28)
    const lv_point_precise_t top[3] = {{ox + G(20), oy + G(12)}, {ox + G(25), oy + G(8)}, {ox + G(25), oy + G(12)}};
    const lv_point_precise_t bottom[3] = {{ox + G(20), oy + G(16)}, {ox + G(25), oy + G(20)}, {ox + G(25), oy + G(16)}};
#undef G
    lv_draw_triangle_dsc_t tri;
    lv_draw_triangle_dsc_init(&tri);
    tri.color = lv_obj_get_style_bg_color(lv_obj_get_child(box, 0), LV_PART_MAIN); /* the body shape carries the icon color */
    tri.opa = LV_OPA_COVER;
    for (unsigned i = 0; i < 3; ++i) {
        tri.p[i] = top[i];
    }
    lv_draw_triangle(layer, &tri);
    for (unsigned i = 0; i < 3; ++i) {
        tri.p[i] = bottom[i];
    }
    lv_draw_triangle(layer, &tri);
}

lv_obj_t *ui_icon_create(lv_obj_t *parent, ui_icon_t icon, int size, lv_color_t color, lv_color_t cutout)
{
    lv_obj_t *box = icon_shape(parent, color, 0, 0, size, size, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    if (icon == UI_ICON_CAMERA) {
        const int body_y = size * 6 / 28;
        const int body_h = size * 20 / 28;
        const int lens = size * 12 / 28;
        icon_shape(box, color, size * 6 / 28, size * 2 / 28, size * 11 / 28, size * 8 / 28, size / 14 + 1); /* viewfinder bump */
        icon_shape(box, color, 0, body_y, size, body_h, size / 5);
        icon_shape(box, cutout, (size - lens) / 2, body_y + (body_h - lens) / 2, lens, lens, LV_RADIUS_CIRCLE);
        const int dot = lens / 2;
        icon_shape(box, color, (size - dot) / 2, body_y + (body_h - dot) / 2, dot, dot, LV_RADIUS_CIRCLE);
        return box;
    }
    if (icon == UI_ICON_CAMERA_RECORDER) {
        /* Video-camera glyph: rounded body plus a flared lens wedge. On a 28 px grid the
         * body is x3..20, y7..21 and the wedge spans x20..25, narrow (y12..16) at the body and
         * wide (y8..20) at its end. The flared edges are triangles; the rest is axis-aligned. */
        icon_shape(box, color, size * 3 / 28, size * 7 / 28, size * 17 / 28, size * 14 / 28, size * 3 / 28);
        icon_shape(box, color, size * 19 / 28, size * 12 / 28, size * 6 / 28, size * 4 / 28, 0);
        lv_obj_add_event_cb(box, recorder_wedge_draw, LV_EVENT_DRAW_POST, NULL);
        return box;
    }
    if (icon == UI_ICON_DEVICES) {
        for (int row = 0; row < 3; ++row) {
            const int y = size * (3 + row * 8) / 28;
            icon_shape(box, color, size * 3 / 28, y, size * 22 / 28,
                       size * 6 / 28, size / 10);
            icon_shape(box, cutout, size * 6 / 28, y + size / 28,
                       size * 2 / 28 + 1, size * 2 / 28 + 1, LV_RADIUS_CIRCLE);
        }
        return box;
    }
    const char *symbol = icon == UI_ICON_HOME ? LV_SYMBOL_HOME :
                         icon == UI_ICON_SETTINGS ? LV_SYMBOL_SETTINGS :
                         icon == UI_ICON_BACK ? LV_SYMBOL_LEFT :
                         icon == UI_ICON_ENERGY ? LV_SYMBOL_CHARGE :
                         icon == UI_ICON_TODO ? LV_SYMBOL_LIST : "";
    lv_obj_t *label = lv_label_create(box);
    lv_label_set_text(label, symbol);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_center(label);
    return box;
}
