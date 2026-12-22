#pragma once
#include <stdbool.h>
typedef void *esp_mqtt_client_handle_t;
typedef struct {
    char *topic;
    int topic_len;
    char *data;
    int data_len;
    int total_data_len;
    int current_data_offset;
    bool retain;
} esp_mqtt_event_t, *esp_mqtt_event_handle_t;
int esp_mqtt_client_subscribe(esp_mqtt_client_handle_t client, const char *topic, int qos);
