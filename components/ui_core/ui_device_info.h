#pragma once

/*
 * Device information popup: the central place for connectivity and device facts
 * (Wi-Fi network, IP, signal, broker, firmware, memory, storage). Opened from the footer's
 * connectivity area on every page. It lives on the top layer, updates once a second while
 * open, and is closed with its button or by tapping outside it.
 */

void ui_device_info_open(void);
