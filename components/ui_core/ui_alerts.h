#pragma once

/*
 * Alerts from the gateway (panel_mqtt alerts): the footer bell, a banner for new critical
 * alerts, and the list popup. Everything runs on the UI task; the footer's one-second refresh
 * calls ui_alerts_poll().
 */

#include <stdbool.h>

#include "panel_mqtt.h"

typedef struct {
    unsigned count;
    panel_alert_severity_t worst; /* meaningful only when count > 0 */
    const panel_alert_t *top;     /* the most severe alert, NULL when none; valid until the next poll */
} ui_alerts_summary_t;

/** Refresh from the latest list, show a banner for any new critical alert, and summarise. */
const ui_alerts_summary_t *ui_alerts_poll(void);

/** Open the alert list on the top layer; tap outside it or Close to dismiss the popup. */
void ui_alerts_open(void);
