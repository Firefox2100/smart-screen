/* Electricity and gas summary. */
#include "panel_mqtt_internal.h"

#include <math.h>
#include <string.h>

#include "esp_timer.h"

static panel_energy_t energy_state; /* guarded by panel_state_lock */

static void parse_fuel(const cJSON *object, panel_fuel_t *fuel)
{
    for (unsigned i = 0; i < PANEL_ENERGY_DAYS; ++i) fuel->kwh[i] = fuel->cost[i] = NAN;
    if (!cJSON_IsObject(object)) return;
    double rate, standing;
    fuel->rates_available = panel_json_number(object, "rate", 0, 1000, &rate) &&
                            panel_json_number(object, "standing", 0, 10000, &standing);
    if (fuel->rates_available) {
        fuel->rate_pence = (float)rate;
        fuel->standing_pence = (float)standing;
    }
    const char *const keys[2] = {"kwh", "cost"};
    float *const targets[2] = {fuel->kwh, fuel->cost};
    for (unsigned k = 0; k < 2; ++k) {
        const cJSON *array = cJSON_GetObjectItemCaseSensitive(object, keys[k]);
        const int count = cJSON_IsArray(array) ? cJSON_GetArraySize(array) : 0;
        for (int i = 0; i < count && i < PANEL_ENERGY_DAYS; ++i) {
            const cJSON *value = cJSON_GetArrayItem(array, i);
            if (cJSON_IsNumber(value) && isfinite(value->valuedouble) && value->valuedouble >= 0 &&
                value->valuedouble < 1000000) {
                /* Right-align so the last element is today even if the gateway sends fewer days. */
                targets[k][PANEL_ENERGY_DAYS - count + i] = (float)value->valuedouble;
            }
        }
    }
}

static void update_energy(const cJSON *root, bool retained)
{
    panel_energy_t energy = {0};
    const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "status"));
    if (status && !strcmp(status, "online")) energy.status = PANEL_DEVICE_ONLINE;
    else if (status && !strcmp(status, "offline")) energy.status = PANEL_DEVICE_OFFLINE;
    else return;
    panel_json_timestamp(root, &energy.observed);
    panel_json_string(cJSON_GetObjectItemCaseSensitive(root, "tariff"), energy.tariff, sizeof(energy.tariff));
    parse_fuel(cJSON_GetObjectItemCaseSensitive(root, "electricity"), &energy.electricity);
    parse_fuel(cJSON_GetObjectItemCaseSensitive(root, "gas"), &energy.gas);
    if (!retained) energy.live_received_us = esp_timer_get_time();
    portENTER_CRITICAL(&panel_state_lock);
    energy_state = energy;
    portEXIT_CRITICAL(&panel_state_lock);
}

void panel_mqtt_get_energy(panel_energy_t *out)
{
    portENTER_CRITICAL(&panel_state_lock);
    *out = energy_state;
    portEXIT_CRITICAL(&panel_state_lock);
}

bool panel_mqtt_energy_is_stale(const panel_energy_t *energy, bool online)
{
    if (!online || energy->status != PANEL_DEVICE_ONLINE) return true;
    const int32_t age = panel_mqtt_energy_age_seconds(energy);
    if (age >= 0) return age > 900;
    return energy->live_received_us == 0 ||
           esp_timer_get_time() - energy->live_received_us > 900000000;
}

int32_t panel_mqtt_energy_age_seconds(const panel_energy_t *energy)
{
    return panel_age_seconds(energy->observed);
}

static void on_energy(const char *level, size_t length, const cJSON *root, bool retained)
{
    update_energy(root, retained);
}

const panel_route_t panel_energy_routes[] = {
    {"panel/v1/state/energy", 1, false, on_energy},
    {0},
};
