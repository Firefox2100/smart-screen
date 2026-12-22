/* To-do lists. */
#include "panel_mqtt_internal.h"

#include <inttypes.h>
#include <string.h>

#include "esp_random.h"

#define TODO_COMMAND_TOPIC "panel/v1/command/todo"

static panel_todo_list_t todo_lists[PANEL_TODO_LISTS]; /* guarded by panel_state_lock */

static void update_todo(unsigned slot, const cJSON *root)
{
    panel_todo_list_t list = {0};
    list.present = true;
    panel_json_string(cJSON_GetObjectItemCaseSensitive(root, "name"), list.name, sizeof(list.name));
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(root, "items")) {
        if (list.count >= PANEL_TODO_ITEMS) break;
        panel_todo_item_t *entry = &list.items[list.count];
        if (!cJSON_IsObject(item) ||
            !panel_json_string(cJSON_GetObjectItemCaseSensitive(item, "t"), entry->text, sizeof(entry->text))) {
            continue;
        }
        entry->done = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "d"));
        list.open += !entry->done;
        list.count++;
    }
    portENTER_CRITICAL(&panel_state_lock);
    list.revision = todo_lists[slot].revision + 1;
    todo_lists[slot] = list;
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_mqtt_get_todo(unsigned slot, panel_todo_list_t *out)
{
    if (slot >= PANEL_TODO_LISTS) {
        memset(out, 0, sizeof(*out));
        return;
    }
    portENTER_CRITICAL(&panel_state_lock);
    *out = todo_lists[slot];
    portEXIT_CRITICAL(&panel_state_lock);
}

static bool queue_todo_command(unsigned slot, const char *key, const char *text, const char *done)
{
    const size_t length = text ? strlen(text) : 0;
    if (slot >= PANEL_TODO_LISTS || !length || length > 32) return false;
    char escaped[2 * 32 + 1]; /* JSON string escapes for quotes and backslashes */
    size_t used = 0;
    for (const char *p = text; *p; ++p) {
        if ((unsigned char)*p < 0x20) return false;
        if (*p == '"' || *p == '\\') escaped[used++] = '\\';
        escaped[used++] = *p;
    }
    escaped[used] = '\0';
    panel_mqtt_state_t snapshot = panel_mqtt_state();
    if (!snapshot.connected || !snapshot.gateway_online) return false;
    return panel_command_send(TODO_COMMAND_TOPIC, "{\"id\":\"%08" PRIx32 "\",\"slot\":%u,\"%s\":\"%s\"%s}",
                              esp_random(), slot, key, escaped, done);
}

bool panel_mqtt_send_todo_toggle(unsigned slot, const char *text, bool done)
{
    return queue_todo_command(slot, "text", text, done ? ",\"done\":true" : ",\"done\":false");
}

bool panel_mqtt_send_todo_add(unsigned slot, const char *text)
{
    return queue_todo_command(slot, "add", text, "");
}

static void on_list(const char *level, size_t length, const cJSON *root, bool retained)
{
    if (length == 1 && level[0] >= '0' && level[0] < '0' + PANEL_TODO_LISTS) {
        update_todo((unsigned)(level[0] - '0'), root);
    }
}

const panel_route_t panel_todo_routes[] = {
    {"panel/v1/state/todo/+", 1, false, on_list},
    {0},
};
