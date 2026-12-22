#pragma once

#include <stdbool.h>

#include "esp_err.h"

/*
 * Over-the-air updates. The update address points at a small JSON manifest,
 * {"version":"v1.2.0","url":"https://.../smart_screen.bin"}; the image must be signed with the
 * same key as the running one. A freshly installed image stays on probation until the panel is
 * back on the network, and is otherwise rolled back to the previous one.
 */
typedef enum {
    OTA_NOT_CONFIGURED,
    OTA_IDLE, /* configured, not checked yet */
    OTA_CHECKING,
    OTA_UP_TO_DATE,
    OTA_AVAILABLE,
    OTA_DOWNLOADING,
    OTA_RESTARTING,
    OTA_FAILED,
} ota_state_t;

typedef struct {
    ota_state_t state;
    char current[32];
    char available[32]; /* set in AVAILABLE and later */
    int progress;       /* percent while downloading */
    char error[64];
    bool pending_verify;  /* this image is still on probation */
    char rolled_back[32]; /* version of an image that failed probation, or "" */
} ota_status_t;

void ota_service_init(void);
/** Start a check, or an install of the version found by the last check. False if not possible now. */
bool ota_service_check(void);
bool ota_service_install(void);
void ota_service_get_status(ota_status_t *out);
const char *ota_service_state_name(ota_state_t state);
/** Call every few seconds: confirms or rolls back a new image, and checks periodically. */
void ota_service_tick(bool network_healthy);
