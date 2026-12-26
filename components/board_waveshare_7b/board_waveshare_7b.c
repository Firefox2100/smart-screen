// SPDX-License-Identifier: Apache-2.0
// Adapted from Waveshare's ESP32-S3-Touch-LCD-7B LVGL 9 example.

#include "board_waveshare_7b.h"

#include <stdbool.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"

#define I2C_SDA GPIO_NUM_8
#define I2C_SCL GPIO_NUM_9
#define I2C_FREQUENCY_HZ 400000
#define TOUCH_INTERRUPT GPIO_NUM_4

#define IO_EXPANDER_ADDRESS 0x24
#define IO_EXPANDER_MODE_REGISTER 0x02
#define IO_EXPANDER_OUTPUT_REGISTER 0x03
#define IO_EXPANDER_PWM_REGISTER 0x05
#define IO_EXPANDER_TOUCH_RESET 1
#define IO_EXPANDER_BACKLIGHT_ENABLE 2
#define IO_EXPANDER_SD_CS 4

#define SD_CMD GPIO_NUM_11
#define SD_CLK GPIO_NUM_12
#define SD_D0 GPIO_NUM_13

#define LCD_PIXEL_CLOCK_HZ (24 * 1000 * 1000)
#define LCD_BOUNCE_BUFFER_PIXELS (BOARD_LCD_WIDTH * 20)

static const char *TAG = "board_7b";
static i2c_master_bus_handle_t i2c_bus;
static i2c_master_dev_handle_t io_expander;
static uint8_t io_output = 0xff;
static bool initialized;
static sdmmc_card_t *sd_card;

static esp_err_t io_expander_write(uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(io_expander, data, sizeof(data), 100);
}

static esp_err_t io_expander_set(uint8_t pin, bool high)
{
    if (high) {
        io_output |= (uint8_t)(1U << pin);
    } else {
        io_output &= (uint8_t)~(1U << pin);
    }
    return io_expander_write(IO_EXPANDER_OUTPUT_REGISTER, io_output);
}

static esp_err_t initialize_i2c(void)
{
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &i2c_bus), TAG, "create I2C bus");

    const i2c_device_config_t expander_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = IO_EXPANDER_ADDRESS,
        .scl_speed_hz = I2C_FREQUENCY_HZ,
    };
    ESP_RETURN_ON_ERROR(
        i2c_master_bus_add_device(i2c_bus, &expander_config, &io_expander),
        TAG,
        "attach I/O expander");
    ESP_RETURN_ON_ERROR(io_expander_write(IO_EXPANDER_MODE_REGISTER, 0xff), TAG, "configure I/O expander");
    return io_expander_write(IO_EXPANDER_OUTPUT_REGISTER, io_output);
}

static esp_err_t initialize_panel(esp_lcd_panel_handle_t *panel)
{
    const uint8_t frame_buffer_count = esp_lv_adapter_get_required_frame_buffer_count(
        BOARD_LCD_TEAR_AVOID_MODE,
        ESP_LV_ADAPTER_ROTATE_0);

    const esp_lcd_rgb_panel_config_t config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = LCD_PIXEL_CLOCK_HZ,
            .h_res = BOARD_LCD_WIDTH,
            .v_res = BOARD_LCD_HEIGHT,
            .hsync_pulse_width = 162,
            .hsync_back_porch = 152,
            .hsync_front_porch = 48,
            .vsync_pulse_width = 45,
            .vsync_back_porch = 13,
            .vsync_front_porch = 3,
            .flags.pclk_active_neg = true,
        },
        .data_width = 16,
        .bits_per_pixel = 16,
        .num_fbs = frame_buffer_count,
        .bounce_buffer_size_px = LCD_BOUNCE_BUFFER_PIXELS,
        .sram_trans_align = 4,
        .psram_trans_align = 64,
        .hsync_gpio_num = GPIO_NUM_46,
        .vsync_gpio_num = GPIO_NUM_3,
        .de_gpio_num = GPIO_NUM_5,
        .pclk_gpio_num = GPIO_NUM_7,
        .disp_gpio_num = GPIO_NUM_NC,
        .data_gpio_nums = {
            GPIO_NUM_14, GPIO_NUM_38, GPIO_NUM_18, GPIO_NUM_17,
            GPIO_NUM_10, GPIO_NUM_39, GPIO_NUM_0, GPIO_NUM_45,
            GPIO_NUM_48, GPIO_NUM_47, GPIO_NUM_21, GPIO_NUM_1,
            GPIO_NUM_2, GPIO_NUM_42, GPIO_NUM_41, GPIO_NUM_40,
        },
        .flags.fb_in_psram = true,
    };

    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&config, panel), TAG, "create RGB panel");
    return esp_lcd_panel_init(*panel);
}

static esp_err_t initialize_touch(esp_lcd_touch_handle_t *touch)
{
    const gpio_config_t interrupt_config = {
        .pin_bit_mask = 1ULL << TOUCH_INTERRUPT,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&interrupt_config), TAG, "configure touch interrupt");

    ESP_RETURN_ON_ERROR(io_expander_set(IO_EXPANDER_TOUCH_RESET, false), TAG, "hold touch reset");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(gpio_set_level(TOUCH_INTERRUPT, 0), TAG, "select touch address");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(io_expander_set(IO_EXPANDER_TOUCH_RESET, true), TAG, "release touch reset");
    vTaskDelay(pdMS_TO_TICKS(200));

    esp_lcd_panel_io_handle_t touch_io = NULL;
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    io_config.scl_speed_hz = I2C_FREQUENCY_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &io_config, &touch_io), TAG, "create touch I/O");

    const esp_lcd_touch_config_t touch_config = {
        .x_max = BOARD_LCD_WIDTH,
        .y_max = BOARD_LCD_HEIGHT,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = TOUCH_INTERRUPT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
    };
    return esp_lcd_touch_new_i2c_gt911(touch_io, &touch_config, touch);
}

esp_err_t board_waveshare_7b_init(board_display_t *display)
{
    if (display == NULL || initialized) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "Initialize Waveshare ESP32-S3-Touch-LCD-7B");
    ESP_RETURN_ON_ERROR(initialize_i2c(), TAG, "initialize I2C");
    ESP_RETURN_ON_ERROR(initialize_panel(&display->panel), TAG, "initialize display");
    ESP_RETURN_ON_ERROR(initialize_touch(&display->touch), TAG, "initialize touch");
    ESP_RETURN_ON_ERROR(io_expander_set(IO_EXPANDER_BACKLIGHT_ENABLE, true), TAG, "enable backlight");
    initialized = true;
    return ESP_OK;
}

esp_err_t board_waveshare_7b_set_brightness(uint8_t percent)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }

    // The CH422G backlight PWM is active-low: a smaller duty value produces a
    // brighter display. Keep the public API in intuitive user-facing units.
    const uint8_t pwm = (uint8_t)(((100U - percent) * 255U) / 100U);
    return io_expander_write(IO_EXPANDER_PWM_REGISTER, pwm);
}

esp_err_t board_waveshare_7b_set_backlight(bool on)
{
    if (!initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    return io_expander_set(IO_EXPANDER_BACKLIGHT_ENABLE, on);
}

esp_err_t board_waveshare_7b_mount_sd(const char *mount_path)
{
    if (!initialized || mount_path == NULL || mount_path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }
    if (sd_card != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // In native 1-bit SD mode EXIO4 must remain high; it is the board's SD_CS.
    ESP_RETURN_ON_ERROR(io_expander_set(IO_EXPANDER_SD_CS, true), TAG, "deassert SD select");

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = SD_CLK;
    slot.cmd = SD_CMD;
    slot.d0 = SD_D0;
    slot.width = 1;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 6,
        .allocation_unit_size = 16 * 1024,
        .disk_status_check_enable = true,
    };
    esp_err_t err = esp_vfs_fat_sdmmc_mount(mount_path, &host, &slot, &mount_config, &sd_card);
    if (err == ESP_OK) {
        sdmmc_card_print_info(stdout, sd_card);
    } else {
        sd_card = NULL;
    }
    return err;
}

