#include "ui_nav.h"

#include <stdint.h>

#include "esp_log.h"

#define SLIDE_MS 300

static const char *TAG = "ui_nav";

typedef struct {
    lv_obj_t *screen;
    ui_screen_id_t parent;
    ui_nav_axis_t axis;
    bool overlay;
} screen_entry_t;

/* Snapshot cache: two full-screen RGB565 images (1.2 MB each, PSRAM), least recently used evicted. */
#define SNAPSHOT_SLOTS 2

typedef struct {
    ui_screen_id_t id;
    lv_draw_buf_t *buf;
    uint32_t used;
} snapshot_slot_t;

static snapshot_slot_t slots[SNAPSHOT_SLOTS];
static uint32_t use_counter;

static screen_entry_t screens[UI_SCREEN_COUNT];
static ui_screen_id_t overlay_return = UI_SCREEN_HOME; /* page that opened the overlay */

typedef struct {
    lv_obj_t *anim_screen;
    lv_obj_t *outgoing;
    lv_obj_t *incoming;
    lv_obj_t *target;
    int dx; /* offset of the incoming image at progress 0 */
    int dy;
} slide_t;

static slide_t slide;
static bool sliding;

void ui_nav_register(ui_screen_id_t id, lv_obj_t *screen, ui_screen_id_t parent, ui_nav_axis_t axis)
{
    if (id < UI_SCREEN_COUNT) {
        screens[id] = (screen_entry_t){.screen = screen, .parent = parent, .axis = axis};
    }
}

void ui_nav_register_overlay(ui_screen_id_t id, lv_obj_t *screen, ui_nav_axis_t axis)
{
    if (id < UI_SCREEN_COUNT) {
        screens[id] = (screen_entry_t){.screen = screen, .parent = id, .axis = axis, .overlay = true};
    }
}

/* Cached snapshot of a screen, rendering it first if needed. @p keep is never evicted. */
static lv_draw_buf_t *snapshot_of(ui_screen_id_t id, ui_screen_id_t keep)
{
    snapshot_slot_t *victim = NULL;
    for (unsigned i = 0; i < SNAPSHOT_SLOTS; ++i) {
        if (slots[i].buf && slots[i].id == id) {
            slots[i].used = ++use_counter;
            return slots[i].buf;
        }
        bool evictable = !slots[i].buf || slots[i].id != keep;
        if (evictable && (!victim || !slots[i].buf || (victim->buf && slots[i].used < victim->used))) {
            victim = &slots[i];
        }
    }
    if (!victim) {
        return NULL;
    }
    if (victim->buf) {
        lv_draw_buf_destroy(victim->buf); /* free before allocating so peak use stays at two images */
        victim->buf = NULL;
    }
    victim->buf = lv_snapshot_take(screens[id].screen, LV_COLOR_FORMAT_RGB565);
    if (!victim->buf) {
        ESP_LOGW(TAG, "snapshot of screen %d failed", id);
        return NULL;
    }
    victim->id = id;
    victim->used = ++use_counter;
    return victim->buf;
}

void ui_nav_prewarm(ui_screen_id_t id)
{
    if (id < UI_SCREEN_COUNT && screens[id].screen) {
        snapshot_of(id, id);
    }
}

static void slide_progress(void *var, int32_t progress)
{
    (void)var;
    /* progress 0..1000: outgoing leaves opposite to the incoming direction. */
    lv_obj_set_pos(slide.outgoing, -slide.dx * progress / 1000, -slide.dy * progress / 1000);
    lv_obj_set_pos(slide.incoming, slide.dx * (1000 - progress) / 1000, slide.dy * (1000 - progress) / 1000);
}

static void slide_done(lv_anim_t *anim)
{
    (void)anim;
    lv_screen_load(slide.target);
    lv_obj_delete(slide.anim_screen);
    sliding = false;
}

static void start_slide(lv_draw_buf_t *from, lv_draw_buf_t *to, lv_obj_t *target, int dx, int dy)
{
    slide.target = target;
    slide.dx = dx;
    slide.dy = dy;
    slide.anim_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(slide.anim_screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(slide.anim_screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(slide.anim_screen, false);

    slide.outgoing = lv_image_create(slide.anim_screen);
    lv_image_set_src(slide.outgoing, from);
    slide.incoming = lv_image_create(slide.anim_screen);
    lv_image_set_src(slide.incoming, to);
    slide_progress(NULL, 0);

    sliding = true;
    lv_screen_load(slide.anim_screen);

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, slide.anim_screen);
    lv_anim_set_exec_cb(&anim, slide_progress);
    lv_anim_set_values(&anim, 0, 1000);
    lv_anim_set_duration(&anim, SLIDE_MS);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&anim, slide_done);
    lv_anim_start(&anim);
}

void ui_nav_open(ui_screen_id_t id)
{
    if (id >= UI_SCREEN_COUNT || !screens[id].screen || sliding) {
        return;
    }
    lv_obj_t *current = lv_screen_active();
    if (current == screens[id].screen) {
        return;
    }
    ui_screen_id_t from = id;
    for (unsigned i = 0; i < UI_SCREEN_COUNT; ++i) {
        if (screens[i].screen == current) {
            from = (ui_screen_id_t)i;
        }
    }

    /* Forward = into a child (it slides in); backward = out to the parent (current slides away).
     * Overlays count as children of whichever page opens them and parents of nothing. */
    bool forward = screens[id].parent == from && id != from;
    bool backward = screens[from].parent == id && id != from;
    if (!forward && !backward && screens[id].overlay && !screens[from].overlay) {
        overlay_return = from;
        forward = true;
    } else if (!forward && !backward && screens[from].overlay && id == overlay_return) {
        backward = true;
    }
    if (from != id && (forward || backward)) {
        ui_nav_axis_t axis = forward ? screens[id].axis : screens[from].axis;
        int sign = forward ? 1 : -1;
        int dx = axis == UI_NAV_AXIS_HORIZONTAL ? sign * LV_HOR_RES
                 : axis == UI_NAV_AXIS_HORIZONTAL_LEFT ? -sign * LV_HOR_RES : 0;
        int dy = axis == UI_NAV_AXIS_VERTICAL ? sign * LV_VER_RES : 0;
        lv_draw_buf_t *snap_from = snapshot_of(from, from);
        lv_draw_buf_t *snap_to = snap_from ? snapshot_of(id, from) : NULL;
        if (snap_from && snap_to) {
            start_slide(snap_from, snap_to, screens[id].screen, dx, dy);
            return;
        }
    }
    lv_screen_load_anim(screens[id].screen, LV_SCREEN_LOAD_ANIM_FADE_IN, 150, 0, false);
}

void ui_nav_back(void)
{
    ui_nav_open(overlay_return);
}

void ui_nav_event_back(lv_event_t *event)
{
    (void)event;
    ui_nav_back();
}

void ui_nav_event_open(lv_event_t *event)
{
    ui_nav_open((ui_screen_id_t)(uintptr_t)lv_event_get_user_data(event));
}
