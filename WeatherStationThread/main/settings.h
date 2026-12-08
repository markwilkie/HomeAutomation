// Station settings set from Home Assistant (PLAN.md M4c). HA publishes the
// values that apply now as one retained JSON message on
// CONFIG_WS_MQTT_CMD_TOPIC; mqtt_report reads it during each report session
// and hands it to settings_apply_json(). Every value is clamped to safe
// limits; a missing or bad field keeps the previous value. Kept in RAM only:
// after a reboot the Kconfig defaults apply until the next report session.
#pragma once
#include <stdbool.h>

typedef struct {
    int interval_s;            // report interval (HA picks day or night)
    int low_batt_mv;           // low-battery mode below this (back 100 mV higher)
    int low_batt_interval_s;   // report interval in low-battery mode
    int poll_period_s;         // Thread SED poll period between reports
    char ota_version[32];      // firmware version HA wants installed, "" = none
    bool anemometer;           // power the anemometer (GPIO6); off = no wind speed, saves 0.1-1.2 mA
    int vane_cal[8];           // vane mV pointing N, NE, ... NW (HA calibration); any 0 = use the old table
    bool vane_live;            // HA's calibration mode: stream the vane reading every second (see station.c)
    bool mux_live;             // HA's sensor-box test: hold the UV/LDR box powered and stream its readings (station.c)
    bool wind_live;            // HA's "Wind live": log every wind pulse gap and stream it (station.c)
} ws_settings_t;

const ws_settings_t *settings_get(void);
// Parse and apply HA's JSON. Returns true if anything changed (logged).
bool settings_apply_json(const char *json, int len);
