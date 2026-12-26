#include <assert.h>

#include "board_waveshare_7b.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "ota_service.h"
#include "panel_mqtt.h"
#include "provision_service.h"
#include "settings_store.h"
#include "storage_service.h"
#include "ui_core.h"
#include "wifi_service.h"

/*
 * LVGL renders in strips of this many rows into an internal-RAM buffer, then the adapter
 * copies each strip to the PSRAM frame buffers. The default (50 rows, 100 KB) does not
 * fit in the largest free DMA-capable internal block (~63 KB at this point of boot), which
 * made the adapter drop out of tear-free mode into a slower fallback. 24 rows is 48 KB.
 * Re-check the boot log for "alloc partial draw buffer" if internal RAM use grows.
 */
#define DRAW_BUFFER_ROWS 24

static const char *TAG = "smart_screen";

/* Internal RAM is the scarce resource; the minimum and largest block show how close it gets. */
static void log_health(void)
{
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const panel_mqtt_state_t mqtt = panel_mqtt_state();
    ESP_LOGI(TAG, "health: internal %u KB free, %u KB minimum, %u KB largest; PSRAM %u KB free; "
             "broker %s, gateway %s",
             (unsigned)(heap_caps_get_free_size(internal) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(internal) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(internal) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             mqtt.connected ? "connected" : "down", mqtt.gateway_online ? "online" : "offline");
}

static void initialize_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_main(void)
{
    initialize_nvs();
    ESP_ERROR_CHECK(settings_store_init());

    board_display_t board = {0};
    ESP_ERROR_CHECK(board_waveshare_7b_init(&board));
    (void)storage_service_init();
    /* After the SD mount, which writes the expander's output register: that write restores the backlight
     * level the expander held before this reset, so a brightness written earlier is lost and a panel
     * reset while dimmed (idle clock) stayed dim. The expander is not reset by a software reset. */
    ESP_ERROR_CHECK(board_waveshare_7b_set_brightness(settings_store_get()->brightness));

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_stack_size = 12 * 1024;
    adapter_config.stack_in_psram = true;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_config));

    const esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    esp_lv_adapter_display_config_t display_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        board.panel,
        NULL,
        BOARD_LCD_WIDTH,
        BOARD_LCD_HEIGHT,
        rotation);
    display_config.profile.use_psram = true;
    display_config.tear_avoid_mode = BOARD_LCD_TEAR_AVOID_MODE;
    display_config.profile.buffer_height = DRAW_BUFFER_ROWS;

    lv_display_t *display = esp_lv_adapter_register_display(&display_config);
    assert(display != NULL);

    esp_lv_adapter_touch_config_t touch_config = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(display, board.touch);
    lv_indev_t *touch = esp_lv_adapter_register_touch(&touch_config);
    assert(touch != NULL);

    /* Network after the display: the draw strip needs a contiguous DMA block, which Wi-Fi's
     * buffers would otherwise break up. */
    ESP_ERROR_CHECK(wifi_service_init());
    ESP_ERROR_CHECK(panel_mqtt_init());
    ota_service_init();
    ESP_ERROR_CHECK(provision_service_start());

    ESP_ERROR_CHECK(esp_lv_adapter_start());

    ESP_ERROR_CHECK(esp_lv_adapter_lock(-1));
    ui_core_init();
    esp_lv_adapter_unlock();

    ESP_LOGI(TAG, "Smart Screen UI ready");

    /* Housekeeping: confirm a freshly updated image once the panel is back online, look for
     * updates, and log memory 45 s after boot and every five minutes. */
    for (unsigned seconds = 5;; seconds += 5) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        wifi_service_snapshot_t wifi;
        wifi_service_get_snapshot(&wifi);
        const panel_mqtt_state_t mqtt = panel_mqtt_state();
        ota_service_tick(wifi.state == WIFI_SERVICE_CONNECTED && (!mqtt.configured || mqtt.connected));
        if (seconds % 300 == 45) log_health();
    }
}

