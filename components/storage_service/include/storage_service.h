#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_MOUNT_PATH "/sdcard"
#define STORAGE_CAMERA_SNAPSHOT_PATH STORAGE_MOUNT_PATH "/cameras/snapshots"

typedef struct storage_snapshot_writer storage_snapshot_writer_t;

esp_err_t storage_service_init(void);
bool storage_service_is_ready(void);
bool storage_snapshot_latest(const char *camera_id, char capture_id[17]);

/* Call these from a worker task. The writer streams to a temporary file and
 * publishes the completed JPEG with an atomic rename. Capture IDs are UTC
 * timestamps in YYYYMMDDTHHMMSSZ form. */
esp_err_t storage_snapshot_begin(const char *camera_id, const char *capture_id,
                                 storage_snapshot_writer_t **writer);
esp_err_t storage_snapshot_write(storage_snapshot_writer_t *writer,
                                 const void *data, size_t length);
esp_err_t storage_snapshot_finish(storage_snapshot_writer_t *writer);
void storage_snapshot_abort(storage_snapshot_writer_t *writer);

#ifdef __cplusplus
}
#endif
