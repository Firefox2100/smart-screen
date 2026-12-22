#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
typedef struct storage_snapshot_writer storage_snapshot_writer_t;
bool storage_service_is_ready(void);
esp_err_t storage_snapshot_begin(const char *camera, const char *capture, storage_snapshot_writer_t **writer);
esp_err_t storage_snapshot_write(storage_snapshot_writer_t *writer, const void *data, size_t size);
esp_err_t storage_snapshot_finish(storage_snapshot_writer_t *writer);
void storage_snapshot_abort(storage_snapshot_writer_t *writer);
