#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_lv_adapter_display.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_LCD_WIDTH 1024
#define BOARD_LCD_HEIGHT 600

/*
 * Tear-avoidance mode shared by the RGB panel (frame buffer count) and the LVGL display
 * registration. Double buffering keeps two PSRAM frame buffers instead of three, which
 * frees 1.2 MB of PSRAM for page snapshots.
 */
#define BOARD_LCD_TEAR_AVOID_MODE ESP_LV_ADAPTER_TEAR_AVOID_MODE_DOUBLE_PARTIAL

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_touch_handle_t touch;
} board_display_t;

esp_err_t board_waveshare_7b_init(board_display_t *display);
esp_err_t board_waveshare_7b_set_brightness(uint8_t percent);
/** Switch the backlight itself off or on (the level set above is kept by the expander, but write it again after
 *  turning the light back on: the expander's output-register writes disturb it). */
esp_err_t board_waveshare_7b_set_backlight(bool on);
esp_err_t board_waveshare_7b_mount_sd(const char *mount_path);

#ifdef __cplusplus
}
#endif

