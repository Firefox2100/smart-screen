#include "ui_light.h"

#include <math.h>
#include <stdio.h>

#include "board_waveshare_7b.h"
#include "esp_heap_caps.h"
#include "ui_theme.h"

#define DEFAULT_KELVIN_MIN 2500
#define DEFAULT_KELVIN_MAX 6500
#define BAR_SEGMENTS 48
#define BAR_HEIGHT 28
#define CONTROL_W 520

typedef enum { BAR_KELVIN, BAR_HUE, BAR_SOFTNESS, BAR_BRIGHTNESS } bar_kind_t;

typedef struct {
    lv_obj_t *overlay;
    lv_obj_t *preview, *name, *detail;
    lv_obj_t *white_panel, *color_panel;
    lv_obj_t *white_button, *color_button;
    lv_obj_t *kelvin_slider, *hue_slider, *saturation_slider, *brightness_slider;
    lv_obj_t *bars[4];
    lv_obj_t *apply;
    ui_light_apply_cb apply_cb;
    unsigned index;
    bool color_mode;
    int hue, saturation, kelvin, kelvin_min, kelvin_max, brightness;
} dialog_t;

static dialog_t *dialog; /* allocated while open */

static const struct {
    const char *name;
    int hue;
} palette[] = {{"Red", 0}, {"Orange", 25}, {"Yellow", 50}, {"Green", 120},
               {"Cyan", 180}, {"Blue", 225}, {"Purple", 275}, {"Pink", 320}};

/* ---- colours --------------------------------------------------------- */

/* Black-body approximation (Tanner Helland) of a colour temperature in kelvin. */
static lv_color_t kelvin_color(int kelvin)
{
    const float t = (float)kelvin / 100.0f;
    float red = 255, green, blue = 255;
    if (t <= 66) {
        green = 99.4708025861f * logf(t) - 161.1195681661f;
    } else {
        red = 329.698727446f * powf(t - 60, -0.1332047592f);
        green = 288.1221695283f * powf(t - 60, -0.0755148492f);
    }
    if (t < 66) blue = t <= 19 ? 0 : 138.5177312231f * logf(t - 10) - 305.0447927307f;
    const float channels[3] = {red, green, blue};
    uint8_t rgb[3];
    for (unsigned i = 0; i < 3; ++i) rgb[i] = (uint8_t)(channels[i] < 0 ? 0 : channels[i] > 255 ? 255 : channels[i]);
    return lv_color_make(rgb[0], rgb[1], rgb[2]);
}

lv_color_t ui_light_color(const panel_light_t *light)
{
    if (light->mode == PANEL_LIGHT_MODE_WHITE && light->kelvin > 0) return kelvin_color(light->kelvin);
    if (light->hue >= 0 && light->saturation >= 0) {
        return lv_color_hsv_to_rgb(light->hue % 360, light->saturation, 100);
    }
    return lv_color_hex(0xffd68c);
}

static lv_color_t current_color(const dialog_t *d)
{
    return d->color_mode ? lv_color_hsv_to_rgb(d->hue % 360, d->saturation, 100) : kelvin_color(d->kelvin);
}

static lv_color_t bar_color(const dialog_t *d, bar_kind_t kind, float position)
{
    switch (kind) {
    case BAR_KELVIN:
        return kelvin_color(d->kelvin_min + (int)(position * (d->kelvin_max - d->kelvin_min)));
    case BAR_HUE:
        return lv_color_hsv_to_rgb((uint16_t)(position * 359), 100, 100);
    case BAR_SOFTNESS: /* pale to vivid at the chosen hue */
        return lv_color_hsv_to_rgb(d->hue % 360, (uint8_t)(position * 100), 100);
    case BAR_BRIGHTNESS: /* dark to the colour being set */
    default:
        return lv_color_mix(current_color(d), lv_color_hex(0x15191f), (uint8_t)(position * 255));
    }
}

static void draw_bar(lv_event_t *event)
{
    lv_obj_t *bar = lv_event_get_target_obj(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    if (!dialog) return;
    lv_area_t area;
    lv_obj_get_coords(bar, &area);
    const bar_kind_t kind = (bar_kind_t)(uintptr_t)lv_obj_get_user_data(bar);
    const int width = lv_area_get_width(&area);
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = LV_OPA_COVER;
    for (int i = 0; i < BAR_SEGMENTS; ++i) {
        rect.bg_color = bar_color(dialog, kind, (float)i / (BAR_SEGMENTS - 1));
        const lv_area_t cell = {area.x1 + width * i / BAR_SEGMENTS, area.y1,
                                area.x1 + width * (i + 1) / BAR_SEGMENTS - 1, area.y2};
        lv_draw_rect(layer, &rect, &cell);
    }
}

/* ---- wording --------------------------------------------------------- */

static const char *white_name(int kelvin)
{
    return kelvin < 2900 ? "Warm white" : kelvin < 3700 ? "Soft white" : kelvin < 4800 ? "Neutral white" :
           kelvin < 5800 ? "Daylight" : "Cool white";
}

static const char *hue_name(int hue)
{
    hue %= 360;
    return hue < 15 ? "Red" : hue < 40 ? "Orange" : hue < 70 ? "Yellow" : hue < 160 ? "Green" :
           hue < 200 ? "Cyan" : hue < 255 ? "Blue" : hue < 295 ? "Purple" : hue < 340 ? "Pink" : "Red";
}

static void update_preview(void)
{
    if (!dialog) return;
    /* The circle is dimmed with the brightness so the effect of the slider is visible too. */
    const lv_color_t shown = lv_color_mix(current_color(dialog), lv_color_black(),
                                          (uint8_t)(70 + 185 * dialog->brightness / 100));
    lv_obj_set_style_bg_color(dialog->preview, shown, 0);
    lv_obj_set_style_shadow_color(dialog->preview, shown, 0);
    char text[48];
    if (dialog->color_mode) {
        const char *strength = dialog->saturation < 30 ? "Pale " : dialog->saturation < 65 ? "Soft " : "";
        snprintf(text, sizeof(text), dialog->saturation < 8 ? "White" : "%s%s", strength, hue_name(dialog->hue));
        ui_label_set(dialog->name, text);
        snprintf(text, sizeof(text), "%d%% brightness", dialog->brightness);
    } else {
        ui_label_set(dialog->name, white_name(dialog->kelvin));
        snprintf(text, sizeof(text), "%d K, %d%% brightness", dialog->kelvin, dialog->brightness);
    }
    ui_label_set(dialog->detail, text);
    for (unsigned i = 0; i < 4; ++i) lv_obj_invalidate(dialog->bars[i]);
}

/* ---- events ---------------------------------------------------------- */

static void show_mode(bool color)
{
    dialog->color_mode = color;
    ui_hidden_set(dialog->white_panel, color);
    ui_hidden_set(dialog->color_panel, !color);
    lv_obj_set_style_bg_color(dialog->white_button, color ? UI_COLOR_SURFACE_ALT : UI_COLOR_ACCENT_SURFACE, 0);
    lv_obj_set_style_bg_color(dialog->color_button, color ? UI_COLOR_ACCENT_SURFACE : UI_COLOR_SURFACE_ALT, 0);
    update_preview();
}

static void mode_pressed(lv_event_t *event)
{
    show_mode(lv_event_get_user_data(event) != NULL);
}

static void slider_changed(lv_event_t *event)
{
    lv_obj_t *slider = lv_event_get_target_obj(event);
    const int value = lv_slider_get_value(slider);
    if (slider == dialog->kelvin_slider) dialog->kelvin = value;
    else if (slider == dialog->hue_slider) dialog->hue = value;
    else if (slider == dialog->saturation_slider) dialog->saturation = value;
    else dialog->brightness = value;
    update_preview();
}

static void preset_white(lv_event_t *event)
{
    int kelvin = (int)(uintptr_t)lv_event_get_user_data(event);
    kelvin = kelvin < dialog->kelvin_min ? dialog->kelvin_min : kelvin > dialog->kelvin_max ? dialog->kelvin_max : kelvin;
    dialog->kelvin = kelvin;
    lv_slider_set_value(dialog->kelvin_slider, kelvin, LV_ANIM_OFF);
    update_preview();
}

static void preset_color(lv_event_t *event)
{
    dialog->hue = palette[(uintptr_t)lv_event_get_user_data(event)].hue;
    if (dialog->saturation < 60) dialog->saturation = 100;
    lv_slider_set_value(dialog->hue_slider, dialog->hue, LV_ANIM_OFF);
    lv_slider_set_value(dialog->saturation_slider, dialog->saturation, LV_ANIM_OFF);
    update_preview();
}

static void close_dialog(lv_event_t *event)
{
    (void)event;
    if (!dialog) return;
    lv_obj_delete(dialog->overlay);
    heap_caps_free(dialog);
    dialog = NULL;
}

static void apply_pressed(lv_event_t *event)
{
    (void)event;
    const bool sent = dialog->color_mode
        ? dialog->apply_cb(dialog->index, dialog->brightness, dialog->hue, dialog->saturation, -1)
        : dialog->apply_cb(dialog->index, dialog->brightness, -1, -1, dialog->kelvin);
    if (sent) close_dialog(NULL);
}

/* ---- construction ---------------------------------------------------- */

/* A painted strip with a transparent slider on top: only the round handle of the slider shows. */
static lv_obj_t *add_strip(lv_obj_t *parent, bar_kind_t kind, int y, int min, int max, int value)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, CONTROL_W, BAR_HEIGHT);
    lv_obj_set_pos(bar, 0, y);
    lv_obj_set_clickable(bar, false);
    lv_obj_set_user_data(bar, (void *)(uintptr_t)kind);
    lv_obj_add_event_cb(bar, draw_bar, LV_EVENT_DRAW_MAIN_END, NULL);
    dialog->bars[kind] = bar;

    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_size(slider, CONTROL_W, BAR_HEIGHT);
    lv_obj_set_pos(slider, 0, y);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_opa(slider, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, 3, LV_PART_KNOB);
    lv_obj_set_style_border_color(slider, lv_color_hex(0x0b0e14), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, slider_changed, LV_EVENT_VALUE_CHANGED, NULL);
    return slider;
}

static lv_obj_t *add_caption(lv_obj_t *parent, const char *text, int x, int y, int width, lv_text_align_t align)
{
    lv_obj_t *label = ui_label_create(parent, &lv_font_montserrat_14, UI_COLOR_MUTED, text);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

static lv_obj_t *add_panel(lv_obj_t *parent, int y)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, CONTROL_W, 190);
    lv_obj_set_pos(panel, 250, y);
    lv_obj_set_scrollable(panel, false);
    return panel;
}

static lv_obj_t *add_button(lv_obj_t *parent, const char *text, int x, int y, int width, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *button = ui_button_create(parent, text, width, 48);
    lv_obj_set_pos(button, x, y);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, arg);
    return button;
}

void ui_light_dialog_open(lv_obj_t *parent, unsigned index, const char *name, const panel_light_t *light,
                          ui_light_apply_cb apply)
{
    if (dialog) return;
    dialog = heap_caps_calloc(1, sizeof(*dialog), MALLOC_CAP_SPIRAM);
    if (!dialog) return;
    dialog->index = index;
    dialog->apply_cb = apply;
    dialog->kelvin_min = light->kelvin_min > 0 ? light->kelvin_min : DEFAULT_KELVIN_MIN;
    dialog->kelvin_max = light->kelvin_max > dialog->kelvin_min ? light->kelvin_max : DEFAULT_KELVIN_MAX;
    dialog->kelvin = light->kelvin >= dialog->kelvin_min && light->kelvin <= dialog->kelvin_max ? light->kelvin : 3000;
    dialog->hue = light->hue >= 0 ? light->hue % 360 : 30;
    dialog->saturation = light->saturation >= 0 ? light->saturation : 100;
    dialog->brightness = light->brightness > 0 ? light->brightness : 100;
    dialog->color_mode = light->mode == PANEL_LIGHT_MODE_COLOR ||
                         (light->mode == PANEL_LIGHT_MODE_UNKNOWN && light->hue >= 0 && light->saturation > 15);
    if (!dialog->color_mode && light->mode == PANEL_LIGHT_MODE_WHITE) dialog->saturation = 100; /* the reported pair is derived */

    dialog->overlay = lv_obj_create(parent);
    lv_obj_set_size(dialog->overlay, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_style_bg_color(dialog->overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dialog->overlay, LV_OPA_70, 0);
    lv_obj_set_style_border_width(dialog->overlay, 0, 0);
    lv_obj_set_scrollable(dialog->overlay, false);
    lv_obj_t *box = lv_obj_create(dialog->overlay);
    lv_obj_set_size(box, 820, 520);
    lv_obj_center(box);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_bg_color(box, UI_COLOR_SURFACE, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 20, 0);
    lv_obj_set_scrollable(box, false);

    char title[40];
    snprintf(title, sizeof(title), "%s light", name);
    lv_obj_set_pos(ui_label_create(box, &lv_font_montserrat_24, UI_COLOR_TEXT, title), 28, 22);

    /* What the light will look like, in words and colour. */
    dialog->preview = lv_obj_create(box);
    lv_obj_remove_style_all(dialog->preview);
    lv_obj_set_size(dialog->preview, 130, 130);
    lv_obj_set_pos(dialog->preview, 50, 90);
    lv_obj_set_style_radius(dialog->preview, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dialog->preview, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dialog->preview, 3, 0);
    lv_obj_set_style_border_color(dialog->preview, UI_COLOR_BORDER, 0);
    lv_obj_set_style_shadow_width(dialog->preview, 36, 0);
    lv_obj_set_style_shadow_opa(dialog->preview, LV_OPA_50, 0);
    lv_obj_set_clickable(dialog->preview, false);
    dialog->name = ui_label_create(box, &lv_font_montserrat_20, UI_COLOR_TEXT, "");
    lv_obj_set_width(dialog->name, 210);
    lv_obj_set_style_text_align(dialog->name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(dialog->name, 10, 244);
    dialog->detail = ui_label_create(box, &lv_font_montserrat_14, UI_COLOR_MUTED, "");
    lv_obj_set_width(dialog->detail, 210);
    lv_obj_set_style_text_align(dialog->detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(dialog->detail, 10, 276);

    dialog->white_button = add_button(box, "White", 250, 76, 160, mode_pressed, NULL);
    dialog->color_button = add_button(box, "Colour", 424, 76, 160, mode_pressed, (void *)1);

    /* White: warm to cool. */
    dialog->white_panel = add_panel(box, 140);
    add_caption(dialog->white_panel, "Warm", 0, 0, 120, LV_TEXT_ALIGN_LEFT);
    add_caption(dialog->white_panel, "Cool", CONTROL_W - 120, 0, 120, LV_TEXT_ALIGN_RIGHT);
    dialog->kelvin_slider = add_strip(dialog->white_panel, BAR_KELVIN, 24, dialog->kelvin_min, dialog->kelvin_max,
                                      dialog->kelvin);
    static const struct {
        const char *label;
        int kelvin;
    } whites[] = {{"Candle", 2500}, {"Warm", 2700}, {"Neutral", 4000}, {"Cool", 6000}};
    for (unsigned i = 0; i < 4; ++i) {
        add_button(dialog->white_panel, whites[i].label, (int)i * 132, 88, 120, preset_white,
                   (void *)(uintptr_t)whites[i].kelvin);
    }

    /* Colour: pick a hue from the rainbow, then how vivid it is. */
    dialog->color_panel = add_panel(box, 140);
    add_caption(dialog->color_panel, "Colour", 0, 0, 200, LV_TEXT_ALIGN_LEFT);
    dialog->hue_slider = add_strip(dialog->color_panel, BAR_HUE, 24, 0, 359, dialog->hue);
    add_caption(dialog->color_panel, "Pale", 0, 62, 120, LV_TEXT_ALIGN_LEFT);
    add_caption(dialog->color_panel, "Vivid", CONTROL_W - 120, 62, 120, LV_TEXT_ALIGN_RIGHT);
    dialog->saturation_slider = add_strip(dialog->color_panel, BAR_SOFTNESS, 86, 0, 100, dialog->saturation);
    for (unsigned i = 0; i < sizeof(palette) / sizeof(palette[0]); ++i) {
        lv_obj_t *dot = lv_button_create(dialog->color_panel);
        lv_obj_set_size(dot, 48, 48);
        lv_obj_set_pos(dot, (int)i * 68, 134);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hsv_to_rgb(palette[i].hue, 100, 100), 0);
        lv_obj_set_style_border_width(dot, 2, 0);
        lv_obj_set_style_border_color(dot, UI_COLOR_BORDER, 0);
        lv_obj_set_style_shadow_width(dot, 0, 0);
        lv_obj_add_event_cb(dot, preset_color, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }

    add_caption(box, "Brightness", 250, 344, 200, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *brightness_area = lv_obj_create(box);
    lv_obj_remove_style_all(brightness_area);
    lv_obj_set_size(brightness_area, CONTROL_W, BAR_HEIGHT + 4);
    lv_obj_set_pos(brightness_area, 250, 366);
    lv_obj_set_scrollable(brightness_area, false);
    dialog->brightness_slider = add_strip(brightness_area, BAR_BRIGHTNESS, 0, 1, 100, dialog->brightness);

    lv_obj_t *cancel = add_button(box, "Cancel", 250, 440, 140, close_dialog, NULL);
    (void)cancel;
    dialog->apply = add_button(box, light->on ? "Apply" : "Turn on and apply", 404, 440, 220, apply_pressed, NULL);
    show_mode(dialog->color_mode);
}

bool ui_light_dialog_is_open(void)
{
    return dialog != NULL;
}

void ui_light_dialog_set_ready(bool ready)
{
    if (!dialog) return;
    if (ready) lv_obj_remove_state(dialog->apply, LV_STATE_DISABLED);
    else lv_obj_add_state(dialog->apply, LV_STATE_DISABLED);
}
