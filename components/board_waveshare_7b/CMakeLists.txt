idf_component_register(
    SRCS "board_waveshare_7b.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_driver_sdmmc esp_lcd esp_lvgl_adapter esp_lcd_touch_gt911 fatfs sdmmc
)

