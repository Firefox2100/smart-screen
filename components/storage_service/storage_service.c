#include "storage_service.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "board_waveshare_7b.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define SNAPSHOT_MAX_BYTES (512U * 1024U)
#define SNAPSHOT_RETENTION_PER_CAMERA 16
#define PATH_CAPACITY 192

static const char *TAG = "storage";
static const char *const directories[] = {
    STORAGE_MOUNT_PATH "/config",
    STORAGE_MOUNT_PATH "/cameras",
    STORAGE_CAMERA_SNAPSHOT_PATH,
    STORAGE_CAMERA_SNAPSHOT_PATH "/front-door",
    STORAGE_MOUNT_PATH "/albums",
    STORAGE_MOUNT_PATH "/cache",
    STORAGE_MOUNT_PATH "/cache/monitoring",
};

static bool ready;
static SemaphoreHandle_t filesystem_lock;
static portMUX_TYPE latest_lock = portMUX_INITIALIZER_UNLOCKED;
/* Newest saved capture of each camera (or of its "-thumb" companion), so the UI never has to
 * scan the card. Filled at mount and whenever a snapshot is finished. */
#define LATEST_SLOTS 8
static struct {
    char camera[33];
    char capture[17];
} latest_cache[LATEST_SLOTS];

static void remember_latest(const char *camera, const char *capture)
{
    portENTER_CRITICAL(&latest_lock);
    int free_slot = -1;
    bool stored = false;
    for (int i = 0; i < LATEST_SLOTS && !stored; ++i) {
        if (!strcmp(latest_cache[i].camera, camera)) {
            strlcpy(latest_cache[i].capture, capture, sizeof(latest_cache[i].capture));
            stored = true;
        } else if (free_slot < 0 && latest_cache[i].camera[0] == '\0') {
            free_slot = i;
        }
    }
    if (!stored && free_slot >= 0) {
        strlcpy(latest_cache[free_slot].camera, camera, sizeof(latest_cache[free_slot].camera));
        strlcpy(latest_cache[free_slot].capture, capture, sizeof(latest_cache[free_slot].capture));
    }
    portEXIT_CRITICAL(&latest_lock);
}

struct storage_snapshot_writer {
    FILE *file;
    char temporary_path[PATH_CAPACITY];
    char final_path[PATH_CAPACITY];
    char camera_path[PATH_CAPACITY];
    size_t bytes_written;
    uint8_t first_bytes[2];
    uint8_t last_bytes[2];
    size_t first_count;
    size_t last_count;
};

static bool valid_camera_id(const char *value)
{
    if (value == NULL || value[0] == '\0' || strlen(value) > 32) {
        return false;
    }
    for (const char *p = value; *p != '\0'; ++p) {
        if (!( (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
               *p == '-' || *p == '_' )) {
            return false;
        }
    }
    return true;
}

static bool valid_capture_id(const char *value)
{
    if (value == NULL || strlen(value) != 16 || value[8] != 'T' || value[15] != 'Z') {
        return false;
    }
    for (size_t i = 0; i < 15; ++i) {
        if (i != 8 && (value[i] < '0' || value[i] > '9')) {
            return false;
        }
    }
    return true;
}

static esp_err_t make_directory(const char *path)
{
    int result = mkdir(path, 0775);
    int mkdir_error = errno;
    if (result != 0 && mkdir_error != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s failed: errno=%d", path, mkdir_error);
        return ESP_FAIL;
    }
    struct stat info;
    if (stat(path, &info) != 0) {
        ESP_LOGE(TAG, "stat %s failed: errno=%d", path, errno);
        return ESP_FAIL;
    }
    if (!S_ISDIR(info.st_mode)) {
        ESP_LOGE(TAG, "%s exists but is not a directory (mode=%o)", path,
                 (unsigned)info.st_mode);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void prune_camera_directory(const char *path)
{
    DIR *directory = opendir(path);
    if (directory == NULL) {
        return;
    }

    char oldest[32] = "";
    size_t image_count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        size_t length = strlen(entry->d_name);
        if (length != 20 || strcmp(entry->d_name + 16, ".jpg") != 0) {
            continue;
        }
        ++image_count;
        if (oldest[0] == '\0' || strcmp(entry->d_name, oldest) < 0) {
            strlcpy(oldest, entry->d_name, sizeof(oldest));
        }
    }
    closedir(directory);

    while (image_count > SNAPSHOT_RETENTION_PER_CAMERA && oldest[0] != '\0') {
        char oldest_path[PATH_CAPACITY];
        if (snprintf(oldest_path, sizeof(oldest_path), "%s/%s", path, oldest) >=
            (int)sizeof(oldest_path)) {
            return;
        }
        if (unlink(oldest_path) != 0) {
            return;
        }
        --image_count;
        directory = opendir(path);
        if (directory == NULL) {
            return;
        }
        oldest[0] = '\0';
        while ((entry = readdir(directory)) != NULL) {
            size_t length = strlen(entry->d_name);
            if (length == 20 && strcmp(entry->d_name + 16, ".jpg") == 0 &&
                (oldest[0] == '\0' || strcmp(entry->d_name, oldest) < 0)) {
                strlcpy(oldest, entry->d_name, sizeof(oldest));
            }
        }
        closedir(directory);
    }
}

static void load_latest_captures(void)
{
    DIR *root = opendir(STORAGE_CAMERA_SNAPSHOT_PATH);
    if (root == NULL) {
        return;
    }
    struct dirent *camera;
    while ((camera = readdir(root)) != NULL) {
        if (!valid_camera_id(camera->d_name)) {
            continue;
        }
        char path[PATH_CAPACITY];
        if (snprintf(path, sizeof(path), STORAGE_CAMERA_SNAPSHOT_PATH "/%s", camera->d_name) >=
            (int)sizeof(path)) {
            continue;
        }
        DIR *directory = opendir(path);
        if (directory == NULL) {
            continue;
        }
        char newest[17] = "";
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL) {
            size_t length = strlen(entry->d_name);
            if (length == 20 && !strcmp(entry->d_name + 16, ".jpg") &&
                (newest[0] == '\0' || strncmp(entry->d_name, newest, 16) > 0)) {
                memcpy(newest, entry->d_name, 16);
                newest[16] = '\0';
            }
        }
        closedir(directory);
        if (newest[0]) {
            remember_latest(camera->d_name, newest);
        }
    }
    closedir(root);
}

esp_err_t storage_service_init(void)
{
    if (ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (filesystem_lock == NULL) {
        filesystem_lock = xSemaphoreCreateMutex();
        if (filesystem_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t err = board_waveshare_7b_mount_sd(STORAGE_MOUNT_PATH);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD card unavailable (%s)", esp_err_to_name(err));
        return err;
    }
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        err = make_directory(directories[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot create storage directory %s", directories[i]);
            return err;
        }
    }
    load_latest_captures();
    ready = true;
    ESP_LOGI(TAG, "SD card mounted at %s; camera snapshots: %s",
             STORAGE_MOUNT_PATH, STORAGE_CAMERA_SNAPSHOT_PATH);
    return ESP_OK;
}

bool storage_service_is_ready(void)
{
    return ready;
}

bool storage_snapshot_latest(const char *camera_id, char capture_id[17])
{
    if (!ready || camera_id == NULL || capture_id == NULL || !valid_camera_id(camera_id)) {
        return false;
    }
    capture_id[0] = '\0';
    portENTER_CRITICAL(&latest_lock);
    for (int i = 0; i < LATEST_SLOTS; ++i) {
        if (!strcmp(latest_cache[i].camera, camera_id)) {
            strlcpy(capture_id, latest_cache[i].capture, 17);
        }
    }
    portEXIT_CRITICAL(&latest_lock);
    return capture_id[0] != '\0';
}

esp_err_t storage_snapshot_begin(const char *camera_id, const char *capture_id,
                                 storage_snapshot_writer_t **writer)
{
    if (!ready || writer == NULL || !valid_camera_id(camera_id) ||
        !valid_capture_id(capture_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    *writer = NULL;
    if (xSemaphoreTake(filesystem_lock, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    storage_snapshot_writer_t *active = calloc(1, sizeof(*active));
    if (active == NULL) {
        xSemaphoreGive(filesystem_lock);
        return ESP_ERR_NO_MEM;
    }
    int camera_length = snprintf(active->camera_path, sizeof(active->camera_path),
                                 STORAGE_CAMERA_SNAPSHOT_PATH "/%s", camera_id);
    int final_length = snprintf(active->final_path, sizeof(active->final_path),
                                "%s/%s.jpg", active->camera_path, capture_id);
    int temporary_length = snprintf(active->temporary_path, sizeof(active->temporary_path),
                                    "%s/.%s.part", active->camera_path, capture_id);
    if (camera_length < 0 || camera_length >= (int)sizeof(active->camera_path) ||
        final_length < 0 || final_length >= (int)sizeof(active->final_path) ||
        temporary_length < 0 || temporary_length >= (int)sizeof(active->temporary_path)) {
        free(active);
        xSemaphoreGive(filesystem_lock);
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = make_directory(active->camera_path);
    if (err == ESP_OK) {
        active->file = fopen(active->temporary_path, "wb");
        if (active->file == NULL) {
            err = ESP_FAIL;
        }
    }
    if (err != ESP_OK) {
        free(active);
        xSemaphoreGive(filesystem_lock);
        return err;
    }
    *writer = active;
    return ESP_OK;
}

esp_err_t storage_snapshot_write(storage_snapshot_writer_t *writer,
                                 const void *data, size_t length)
{
    if (writer == NULL || writer->file == NULL || (data == NULL && length != 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (length > SNAPSHOT_MAX_BYTES - writer->bytes_written) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (length != 0 && fwrite(data, 1, length, writer->file) != length) {
        return ESP_FAIL;
    }
    const uint8_t *bytes = data;
    for (size_t i = 0; i < length; ++i) {
        if (writer->first_count < sizeof(writer->first_bytes)) {
            writer->first_bytes[writer->first_count++] = bytes[i];
        }
        if (writer->last_count < sizeof(writer->last_bytes)) {
            writer->last_bytes[writer->last_count++] = bytes[i];
        } else {
            writer->last_bytes[0] = writer->last_bytes[1];
            writer->last_bytes[1] = bytes[i];
        }
    }
    writer->bytes_written += length;
    return ESP_OK;
}

esp_err_t storage_snapshot_finish(storage_snapshot_writer_t *writer)
{
    if (writer == NULL || writer->file == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    if (writer->bytes_written < 4 || writer->first_count < 2 || writer->last_count < 2 ||
        writer->first_bytes[0] != 0xff || writer->first_bytes[1] != 0xd8 ||
        writer->last_bytes[0] != 0xff || writer->last_bytes[1] != 0xd9 ||
        fflush(writer->file) != 0) {
        err = ESP_FAIL;
    }
    if (fclose(writer->file) != 0) {
        err = ESP_FAIL;
    }
    writer->file = NULL;
    if (err == ESP_OK && rename(writer->temporary_path, writer->final_path) != 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        prune_camera_directory(writer->camera_path);
        const char *camera = strrchr(writer->camera_path, '/');
        const size_t name_length = strlen(writer->final_path);
        if (camera != NULL && name_length >= 20) {
            char capture_id[17];
            memcpy(capture_id, writer->final_path + name_length - 20, 16);
            capture_id[16] = '\0';
            remember_latest(camera + 1, capture_id);
        }
    } else {
        unlink(writer->temporary_path);
    }
    free(writer);
    xSemaphoreGive(filesystem_lock);
    return err;
}

void storage_snapshot_abort(storage_snapshot_writer_t *writer)
{
    if (writer == NULL) {
        return;
    }
    if (writer->file != NULL) {
        fclose(writer->file);
    }
    unlink(writer->temporary_path);
    free(writer);
    xSemaphoreGive(filesystem_lock);
}
