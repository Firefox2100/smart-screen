#pragma once

#include "esp_err.h"

/**
 * Serve the USB-to-UART provisioning protocol, used by tools/panel.py.
 *
 * Request: a line "panel {"cmd":"...", ...}". Reply: a line "PANEL {"cmd":"...","ok":true, ...}",
 * or ok false with "error". Log lines may appear between them, so clients match on the prefix.
 * Secrets are accepted but never echoed, returned or logged.
 */
esp_err_t provision_service_start(void);
