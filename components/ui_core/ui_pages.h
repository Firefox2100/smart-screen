#pragma once

/* Page constructors. Each builds its screen from the template and registers it with ui_nav.
 * Call with the LVGL lock held. */

void page_home_create(void);
void page_devices_create(void);
void page_settings_create(void);
void page_wifi_create(void);
void page_cameras_create(void);
void page_energy_create(void);
void page_todo_create(void);
