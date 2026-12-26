#pragma once

#include "panel_mqtt.h"

/* Page constructors. Each builds its screen from the template and registers it with ui_nav.
 * Call with the LVGL lock held. */

void page_home_create(void);
void page_devices_create(void);
void page_settings_create(void);
void page_wifi_create(void);
void page_cameras_create(void);
/** Open the camera detail view for one camera (from another page, e.g. the printer's details). */
void page_cameras_open(panel_camera_id_t camera);
void page_energy_create(void);
void page_todo_create(void);
