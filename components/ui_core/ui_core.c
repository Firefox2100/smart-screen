#include "ui_core.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "ui_idle.h"
#include "ui_nav.h"
#include "ui_pages.h"
#include "ui_theme.h"

/* Snapshots render nested widgets recursively: run in the LVGL task (big stack), not main_task. */
static void prewarm(lv_timer_t *timer)
{
    (void)timer;
    ui_nav_prewarm(UI_SCREEN_HOME);
    ui_nav_prewarm(UI_SCREEN_SETTINGS);
}

void ui_core_init(void)
{
    ui_theme_init();
    page_home_create();
    page_devices_create();
    page_settings_create();
    page_wifi_create();
    page_cameras_create();
    page_energy_create();
    page_todo_create();
    ui_idle_init();
    ESP_LOGI("ui_core", "pages built: %u KB internal RAM, %u KB PSRAM free",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    ui_nav_open(UI_SCREEN_HOME);
    /* Taken right after boot, so the cached images show placeholder values. */
    lv_timer_set_repeat_count(lv_timer_create(prewarm, 100, NULL), 1);
}
