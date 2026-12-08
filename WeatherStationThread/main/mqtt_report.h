// Report transport: direct MQTT to mosquitto on wyse over Thread (PLAN.md M4
// Option B1, chosen by the M4a result 2026-12-06).
#pragma once
#include <stdbool.h>

// One report cycle: connect, publish json to CONFIG_WS_MQTT_TOPIC (QoS 1),
// wait for the PUBACK, disconnect. True once the broker has acknowledged it.
bool mqtt_report_send(const char *json);

// Live mode (HA's vane calibration): after the report, while keep_going()
// says so, stay connected, publish what sample() writes to `topic` every
// period_ms (QoS 0, not retained) and apply settings messages as they
// arrive (that's how HA ends it, and how saved calibration points apply at
// once). Set before mqtt_report_send(); NULL = plain report.
typedef bool (*mqtt_live_keep_fn)(void);
// buf holds 1800 bytes. sample() returns the topic for this sample, or NULL for `topic`.
typedef const char *(*mqtt_live_sample_fn)(char *buf, int len);
// One extra retained message to publish (QoS 0) right after the next report,
// e.g. the boot log. NULL = none. The caller keeps `payload` alive until
// mqtt_report_send() returns.
void mqtt_report_set_extra(const char *topic, const char *payload);
void mqtt_report_set_live(const char *topic, int period_ms, mqtt_live_keep_fn keep_going, mqtt_live_sample_fn sample);
