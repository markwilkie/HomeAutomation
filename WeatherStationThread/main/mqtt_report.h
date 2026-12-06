// Report transport: direct MQTT to mosquitto on wyse over Thread (PLAN.md M4
// Option B1, chosen by the M4a result 2026-12-06).
#pragma once
#include <stdbool.h>

// One report cycle: connect, publish json to CONFIG_WS_MQTT_TOPIC (QoS 1),
// wait for the PUBACK, disconnect. True once the broker has acknowledged it.
bool mqtt_report_send(const char *json);
