// Station sensors (M2): BME280, wind vane, UV/LDR mux, moisture, battery.
// Conversions are ported from the old station (../SmartThings_Edge/Arduino/
// WeatherStation: ADCHandler, WindRainHandler, BME280Handler) unless noted.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool bme_ok;
    float temp_c, humidity_pct, pressure_hpa, dew_point_c, heat_index_c;
    int32_t humidity_raw;        // BME280 humidity ADC count (0.9.4, issue #54)

    int vane_mv;                 // raw, for calibration on the roof
    int wind_dir_deg;            // from HA's calibration, else old table + CONFIG_WS_WIND_DIR_OFFSET
    const char *wind_dir_label;  // N, NE, ...

    // uv_mv / uv_index index = UV1, UV2, UV3 = mux ch 0, 2, 1. The three
    // sensors face different ways, to tell where the sun is (blinds; Mark,
    // 2026-12-15). Which is which was inferred from the hourly peaks of
    // 2026-12-10..14 (issue #55), not checked on the box.
#define UV_MIDDAY   0            // UV1: largest all day
#define UV_SUNSET   1            // UV2: ~0 in the morning, closest to UV1 at 14 h
#define UV_SUNRISE  2            // UV3: strongest relative to UV1 at 09-11 h
    int ldr_mv, uv_mv[3];
    // Diagnostics (0.7.7): the LDR channel read again with the ESP's internal
    // pull-up, then pull-down, on the mux line. Disconnected line: ~3300 / ~0.
    // Mux driving it: both near ldr_mv. Mux unpowered (input clamped): both low.
    int mux_pu_mv, mux_pd_mv;
    float lux, uv_index[3];
    float uv_index_main;         // the midday sensor (was the max of three until 0.9.3)

    bool wet;
    float battery_v;
} sensor_data_t;

void sensors_init(void);
void sensors_read(sensor_data_t *d);
// Vane only, for HA's live calibration mode: raw mV and the direction it maps to.
void sensors_read_vane(int *mv, int *deg, const char **label);
// Sensor-box test (HA, 0.7.8): hold the mux/UV/LDR supply on (EN low)
// between reads so it can be metered, or release it (EN high).
void sensors_mux_hold(bool on);
// The mux channels only (ldr_mv, uv_mv, mux_pu_mv, mux_pd_mv, lux, uv_index*).
void sensors_read_mux(sensor_data_t *d);
// True when HA's 8-point calibration is complete and in use.
bool sensors_vane_calibrated(void);
// 2-minute direction from the vane read every 5 s (0.9.0; primary point
// since 0.9.2). *deg = the 8-point read most often (tie: the one nearer the
// vector mean). Returns the number of readings used, 0 if too few (then the
// outputs are untouched). *steadiness = mean resultant length, 1 = every
// reading the same, ~0 = all over the place. *mean = vector mean (degrees),
// *share = fraction of readings in the winning point.
int sensors_wind_dir_avg(int *deg, float *steadiness, int *mean, float *share);
// 0.9.6: the same window weighted by each reading's own 5-s wind (readings
// under 0.5 kn don't count; neighbours count half). Returns the readings in
// the window, 0 if too few or without speeds (outputs untouched: use
// sensors_wind_dir_avg). *calm = fewer than 4 measurable readings; then *deg
// is the last measured direction (-1: none since boot) and *age_s its age in
// seconds. *share = fraction of the counted wind in the winning point,
// *mean = weighted vector mean (-1 when calm), *n_wind = measurable readings.
int sensors_wind_dir_weighted(int *deg, bool *calm, int *age_s, float *share, int *mean, int *n_wind);
// Pause/resume the 5-s vane readings (off in low-battery mode).
void sensors_vane_sampling(bool on);
// "N", "NE", ... for a direction in degrees.
const char *sensors_dir_label(int deg);
