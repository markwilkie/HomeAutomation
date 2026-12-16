// Station main loop: read sensors and pulse counts every report interval,
// run the cold-charge cutoff, build the report, hand it to the transport,
// and check for OTA updates.
//
// Transport: direct MQTT (PLAN.md M4 Option B1, picked by the M4a result
// 2026-12-06), main/mqtt_report.c. The JSON is also printed to the console.
// Between reports the chip light-sleeps as a Thread SED (PLAN.md M5) while
// the LP core keeps counting wind and rain (M3).
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "board.h"
#include "charge.h"
#include "mqtt_report.h"
#include "ota.h"
#include "settings.h"
#include "logbuf.h"
#include "mbedtls/base64.h"
#include "reach_test.h"
#include "pulses.h"
#include "sensors.h"
#include "status_led.h"
#include "thread_net.h"
#include "station.h"

static const char *TAG = "station";

// Anemometer: 20 pulses per revolution, 1.75 m/s per rev/s (old WindRain.h:
// "1.75 m/s per revolution, 3.9mph, or 20 pulses"). 1.75 m/s = 3.4017 kn.
#define PULSES_PER_REV   20.0f
#define KN_PER_REV_S     3.4017f
// Gust: the highest 5-second average in the report period (ASOS: 5-s
// averages of 1-s counts; Mark 2026-12-07, every gust shown, no ASOS
// reporting filter). 0.7.6-0.7.9 used the 3-s WMO gust, still sent as
// diag.gust3_kn; the old station's single-gap peak is diag.peak_kn.
#define GUST_WINDOW_S    5.0f   // ASOS 5-s gust (0.8.0); the 3-s one stays in diag
// Rain: one count per tip (2 s lockout), 0.0204 in per tip (PLAN.md M3).
#define RAIN_IN_PER_TIP  0.0204f
// Rain rate now (0.8.2, Mark 2026-12-08): one tip's rain over the time
// between the last two tips, or over the time since the last tip once the
// next one is overdue (the rate can only have dropped). 0 when the last tip
// is 30 min old, and when the gap before it was over 30 min (the first tip of
// a shower can't be timed: the bucket may have been part full).
#define RAIN_NOW_MAX_MS  (30u * 60u * 1000u)

static const char *reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep-sleep wake";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_USB:       return "USB";
    default:                return "other";
    }
}

// Report interval: the longest of HA's (day or night) and the low-battery one.
static int report_interval(const ws_settings_t *st, bool low_batt)
{
    return low_batt && st->low_batt_interval_s > st->interval_s ? st->low_batt_interval_s : st->interval_s;
}

// OTA trigger (PLAN.md M4c): HA asks for a version through the settings
// message; backstop after every Thread join and every CONFIG_WS_OTA_BACKSTOP_H
// hours, so a broken MQTT command path can't strand the station. An HA
// request gets up to OTA_TRIES attempts per version, one per report, when
// the download fails or the server can't be reached (on 2026-12-07 a parent
// switch on the roof broke the 0.7.0 download and the old one-try rule left
// it there). A version the manifest doesn't offer or that was rolled back
// (UP_TO_DATE) isn't retried: it waits for the next backstop check instead
// of draining the battery.
#define OTA_TRIES 3
static void ota_maybe_check(bool attached)
{
    static bool was_attached;
    static int64_t last_check_us;
    static char tried[sizeof ((ws_settings_t *)0)->ota_version];
    static int tries;
    const ws_settings_t *st = settings_get();
    const char *running = esp_app_get_description()->version;
    int64_t now = esp_timer_get_time();
    const char *why = NULL;
    if (attached && !was_attached) why = "joined Thread";
    else if (attached && now - last_check_us >= CONFIG_WS_OTA_BACKSTOP_H * 3600LL * 1000000) why = "daily backstop";
    else if (attached && st->ota_version[0] && strcmp(st->ota_version, running) != 0 &&
             (strcmp(st->ota_version, tried) != 0 || tries < OTA_TRIES)) why = "requested by HA";
    was_attached = attached;
    if (!why) return;
    if (strcmp(st->ota_version, tried) != 0) { strcpy(tried, st->ota_version); tries = 0; }
    ESP_LOGI(TAG, "OTA check (%s, attempt %d)", why, tries + 1);
    last_check_us = now;
    ota_result_t r = ota_check(st->ota_version);   // reboots on a successful update
    tries = r == OTA_UP_TO_DATE ? OTA_TRIES : tries + 1;
}

// Power management (PLAN.md M5): automatic light sleep whenever every task
// is idle, at a fixed CPU clock (as ESP-IDF's ot_sleepy_device example).
// The sensor read holds a no-light-sleep lock: its 100 ms MUX settle waits
// would otherwise light-sleep with the sensor power pins in their sleep state.
static esp_pm_lock_handle_t s_awake;

static void power_init(void)
{
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = true,
    };
    ESP_ERROR_CHECK(esp_pm_configure(&pm));
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "sensors", &s_awake));
#endif
}

static void stay_awake(bool on)
{
    if (!s_awake) return;
    if (on) esp_pm_lock_acquire(s_awake);
    else esp_pm_lock_release(s_awake);
}

static double r2(double v) { return isfinite(v) ? round(v * 100) / 100 : 0; }

// ---- Vane calibration mode (HA, PLAN.md M8) ----
// HA's "Vane calibration mode" switch arrives with the settings at a report;
// the station then keeps that MQTT session open and publishes the vane
// reading every second to weatherstation/vane, so the roof calibration
// takes seconds per direction instead of a report interval. At most
// VANE_LIVE_MAX_S per go, and not again until HA has sent the switch off
// (HA also turns it off after 15 min), so a switch left on can't keep the
// station awake.
#define VANE_LIVE_TOPIC   "weatherstation/vane"
#define VANE_LIVE_MAX_S   (15 * 60)
static int64_t s_live_started;
static bool s_live_spent;        // a session ran; wait for the switch to go off first

// The sensor-box test (HA "Sensor box test", 0.7.8) uses the same session
// and limits: the UV/LDR box is held powered (EN low) for the whole session
// so its supply can be metered, and its raw readings go to
// weatherstation/mux every second. Found 2026-12-07: all four mux channels
// read ~0 V on the roof (PLAN.md M8).
#define MUX_LIVE_TOPIC    "weatherstation/mux"

static bool live_keep_inner(void)
{
    const ws_settings_t *st = settings_get();
    if (!st->vane_live && !st->mux_live && !st->wind_live) { s_live_spent = false; s_live_started = 0; return false; }
    if (s_live_spent && !s_live_started) return false;
    if (!s_live_started) { s_live_started = esp_timer_get_time(); s_live_spent = true; }
    if (esp_timer_get_time() - s_live_started > (int64_t)VANE_LIVE_MAX_S * 1000000) {
        ESP_LOGW(TAG, "live mode: %d min limit reached", VANE_LIVE_MAX_S / 60);
        s_live_started = 0;
        return false;
    }
    return true;
}

static bool live_keep(void)
{
    bool keep = live_keep_inner();
    sensors_mux_hold(keep && settings_get()->mux_live);
    pulses_gap_log(keep && settings_get()->wind_live && !settings_get()->mux_live);
    return keep;
}

// Wind live (HA, 0.7.9): every second, the pulses counted, the edges the
// lockout ignored, and every gap between counted pulses (LP ticks, uint16
// little-endian, base64) to weatherstation/windlive. Enough to rebuild the
// pulse train: per-second counts, any window (3 s, one revolution = 20
// pulses), glitches (alternating short/long gaps), and the pulses per
// revolution (a gap pattern repeating every N pulses).
#define WIND_LIVE_TOPIC    "weatherstation/windlive"
#define WIND_LIVE_MAX_GAPS 600

static const char *wind_live_sample(char *buf, int len)
{
    static uint32_t prev_total, prev_rej, seq;
    static int64_t prev_t;
    static uint16_t gaps[WIND_LIVE_MAX_GAPS];
    uint32_t lost, tps;
    int n = pulses_gap_drain(gaps, WIND_LIVE_MAX_GAPS, &lost, &tps);
    uint32_t total = pulses_wind_total(), rej = pulses_wind_rejected();
    int64_t now = esp_timer_get_time();
    bool first = prev_t == 0 || now - prev_t > 5000000;
    int ms = first ? 0 : (int)((now - prev_t) / 1000);
    unsigned dn = first ? 0 : (unsigned)(total - prev_total), dr = first ? 0 : (unsigned)(rej - prev_rej);
    prev_total = total; prev_rej = rej; prev_t = now;
    int h = snprintf(buf, len, "{\"seq\":%lu,\"ms\":%d,\"n\":%u,\"rej\":%u,\"lost\":%lu,\"tps\":%lu,\"g\":\"",
                     (unsigned long)seq++, ms, dn, dr, (unsigned long)lost, (unsigned long)tps);
    size_t olen = 0;
    if (h > 0 && h < len - 3) {
        mbedtls_base64_encode((unsigned char *)buf + h, len - h - 3, &olen, (const unsigned char *)gaps, n * 2);
        snprintf(buf + h + olen, len - h - olen, "\"}");
    }
    return WIND_LIVE_TOPIC;
}

static const char *live_sample(char *buf, int len)
{
    if (settings_get()->wind_live && !settings_get()->mux_live) return wind_live_sample(buf, len);
    stay_awake(true);
    if (settings_get()->mux_live) {
        sensor_data_t d;
        sensors_read_mux(&d);
        stay_awake(false);
        snprintf(buf, len, "{\"ldr_mv\":%d,\"uv_mv\":[%d,%d,%d],\"mux_pu_mv\":%d,\"mux_pd_mv\":%d,\"lux\":%.0f,\"uv\":%.2f}",
                 d.ldr_mv, d.uv_mv[0], d.uv_mv[1], d.uv_mv[2], d.mux_pu_mv, d.mux_pd_mv, d.lux, d.uv_index_main);
        return MUX_LIVE_TOPIC;
    }
    int mv, deg; const char *label;
    sensors_read_vane(&mv, &deg, &label);
    stay_awake(false);
    snprintf(buf, len, "{\"mv\":%d,\"deg\":%d,\"dir\":\"%s\",\"calibrated\":%s}",
             mv, deg, label, sensors_vane_calibrated() ? "true" : "false");
    return VANE_LIVE_TOPIC;
}

static bool report_send(const char *json, bool attached)
{
    printf("REPORT %s\n", json);
    return attached && mqtt_report_send(json);
}

void station_run(void)
{
    ESP_LOGI(TAG, "station %s, reset: %s%s", esp_app_get_description()->version, reset_reason(),
             ota_pending_verify() ? ", NEW OTA IMAGE (unconfirmed)" : "");
    power_init();
    charge_init();
    sensors_init();
    // Awake while the LP-core counter is loaded and started: automatic light
    // sleep is already on (power_init) and would otherwise power the
    // peripheral domain down in the middle of pulses_init's short waits
    // (suspected cause of the counter not starting, 2026-12-07).
    stay_awake(true);
    pulses_init();
    stay_awake(false);
    thread_net_start(true, settings_get()->poll_period_s * 1000u);
    mqtt_report_set_live(VANE_LIVE_TOPIC, 1000, live_keep, live_sample);

    bool low_batt = false;
    int64_t boot_us = esp_timer_get_time();
    for (;;) {
        status_led_set(true);
        sensor_data_t s;
        stay_awake(true);
        sensors_read(&s);
        stay_awake(false);
        // Counts from reports that weren't delivered are carried into this
        // one, so no rain tip or wind pulse is lost to a failed send: rain
        // adds up, wind speed averages over the whole span, gust keeps the
        // shortest gap.
        static pulse_counts_t carry;
        pulse_counts_t pc;
        stay_awake(true);                     // pulses_take may restart the LP core
        pulses_take(&pc);
        stay_awake(false);
        pc.wind_pulses += carry.wind_pulses;
        pc.rain_tips += carry.rain_tips;
        pc.elapsed_ms += carry.elapsed_ms;
        if (carry.wind_shortest_us && (!pc.wind_shortest_us || carry.wind_shortest_us < pc.wind_shortest_us))
            pc.wind_shortest_us = carry.wind_shortest_us;
        if (carry.wind_max3s > pc.wind_max3s) pc.wind_max3s = carry.wind_max3s;
        if (carry.wind_max5s > pc.wind_max5s) pc.wind_max5s = carry.wind_max5s;
        if (carry.elapsed_ms && !carry.wind_valid) pc.wind_valid = false;
        charge_update(s.bme_ok, s.temp_c);

        float secs = pc.elapsed_ms / 1000.0f;
        // Average: the last 2 minutes (ASOS, Mark 2026-12-07), from the LP
        // core's 10-s bins; the whole-period average if that isn't available
        // (shortly after boot or after the anemometer came on, or the clocks
        // disagree). By day the report period is 2 minutes anyway.
        float wind_period = secs > 0 ? pc.wind_pulses / PULSES_PER_REV / secs * KN_PER_REV_S : 0;
        bool have2 = pc.wind2_ms > 0 && pc.elapsed_ms + 1000 >= pc.wind2_ms;
        float wind = have2 ? pc.wind2_pulses / PULSES_PER_REV / (pc.wind2_ms / 1000.0f) * KN_PER_REV_S : wind_period;
        float gust = pc.wind_max5s / GUST_WINDOW_S / PULSES_PER_REV * KN_PER_REV_S;
        float gust3 = pc.wind_max3s / 3.0f / PULSES_PER_REV * KN_PER_REV_S;
        float peak = pc.wind_shortest_us ? (1e6f / pc.wind_shortest_us) / PULSES_PER_REV * KN_PER_REV_S : 0;

        // Low-battery mode (Decision 10): stretch the interval below the
        // threshold (HA setting, default 3.55 V), back to normal 0.1 V higher.
        const ws_settings_t *st = settings_get();
        if (s.battery_v > 0) {
            if (!low_batt && s.battery_v < st->low_batt_mv / 1000.0f) low_batt = true;
            else if (low_batt && s.battery_v > (st->low_batt_mv + 100) / 1000.0f) low_batt = false;
        }
        int interval = report_interval(st, low_batt);
        sensors_vane_sampling(!low_batt);

        // Direction: the primary (most read) 8-point of the 5-s vane
        // readings over 2 minutes (0.9.2; vector mean in 0.9.0/0.9.1); the
        // report's own snapshot when there aren't enough yet.
        int dir_deg = s.wind_dir_deg;
        float dir_steady = 0, dir_share = 0;
        int dir_mean = s.wind_dir_deg;
        int dir_n = sensors_wind_dir_avg(&dir_deg, &dir_steady, &dir_mean, &dir_share);
        int dir_mode = dir_deg;   // unweighted primary point, kept in diag
        // 0.9.6 (Mark 2026-12-16): weighted by wind, calm below 0.5 kn; the
        // unweighted point above when there are no speeds (anemometer off).
        bool calm = false;
        int w_deg = -1, w_age = 0, w_mean = -1, w_n = 0;
        float w_share = 0;
        bool weighted = sensors_wind_dir_weighted(&w_deg, &calm, &w_age, &w_share, &w_mean, &w_n) > 0;
        if (weighted && w_deg >= 0) dir_deg = w_deg;

        uint16_t rloc = 0; int8_t rssi = 0;
        bool attached = thread_net_info(&rloc, &rssi);

        cJSON *j = cJSON_CreateObject();
        if (s.bme_ok) {
            cJSON_AddNumberToObject(j, "temperature", r2(s.temp_c));
            cJSON_AddNumberToObject(j, "humidity", r2(s.humidity_pct));
            cJSON_AddNumberToObject(j, "pressure", r2(s.pressure_hpa));
            cJSON_AddNumberToObject(j, "dew_point", r2(s.dew_point_c));
            cJSON_AddNumberToObject(j, "heat_index", r2(s.heat_index_c));
            // Uncapped humidity above may exceed 100 % (0.9.4, issue #54);
            // the ADC count lets a later fix re-derive it.
            cJSON_AddNumberToObject(j, "humidity_raw", s.humidity_raw);
        }
        // Anemometer off for any of this span (HA setting): no wind speed,
        // rather than a false 0.
        if (pc.wind_valid) {
            cJSON_AddNumberToObject(j, "wind_speed", r2(wind));
            cJSON_AddNumberToObject(j, "wind_gust", r2(gust));
        }
        cJSON_AddBoolToObject(j, "anemometer", pulses_anemometer_on());
        {
            pulse_diag_t pd;
            pulses_diag(&pd);
            cJSON *dg = cJSON_AddObjectToObject(j, "diag");
            cJSON_AddNumberToObject(dg, "wind_pulses", pc.wind_pulses);
            cJSON_AddNumberToObject(dg, "max3s_pulses", pc.wind_max3s);
            cJSON_AddNumberToObject(dg, "max5s_pulses", pc.wind_max5s);
            cJSON_AddNumberToObject(dg, "gust3_kn", r2(gust3));
            cJSON_AddNumberToObject(dg, "mean_period_kn", r2(wind_period));
            cJSON_AddNumberToObject(dg, "mean2_ms", have2 ? pc.wind2_ms : 0);
            cJSON_AddNumberToObject(dg, "peak_kn", r2(peak));
            cJSON_AddNumberToObject(dg, "wind_total", pd.wind_total);
            cJSON_AddNumberToObject(dg, "rain_total", pd.rain_total);
            cJSON_AddBoolToObject(dg, "lp_running", pd.lp_running);
            cJSON_AddNumberToObject(dg, "lp_restarts", pd.lp_restarts);
            cJSON_AddNumberToObject(dg, "lp_mode", pd.lp_mode);
            cJSON_AddNumberToObject(dg, "lp_load_err", pd.lp_load_err);
            cJSON_AddNumberToObject(dg, "lp_run_err", pd.lp_run_err);
            cJSON_AddNumberToObject(dg, "wind_pin", pd.wind_pin);
            cJSON_AddNumberToObject(dg, "anemo_pwr_pin", pd.anemo_pwr_pin);
            cJSON_AddNumberToObject(dg, "wind_rejected", pd.wind_rejected);
            cJSON_AddNumberToObject(dg, "wind_pin_high", pd.wind_pin_high);
            // Raw mux readings (0.7.7): LDR, UV1-3, LDR with pull-up / pull-down.
            cJSON_AddNumberToObject(dg, "ldr_mv", s.ldr_mv);
            cJSON *uvm = cJSON_AddArrayToObject(dg, "uv_mv");
            for (int i = 0; i < 3; i++) cJSON_AddItemToArray(uvm, cJSON_CreateNumber(s.uv_mv[i]));
            cJSON_AddNumberToObject(dg, "mux_pu_mv", s.mux_pu_mv);
            cJSON_AddNumberToObject(dg, "mux_pd_mv", s.mux_pd_mv);
            cJSON_AddNumberToObject(dg, "dir_samples", dir_n);
            cJSON_AddNumberToObject(dg, "dir_steadiness", r2(dir_steady));
            cJSON_AddNumberToObject(dg, "dir_now", s.wind_dir_deg);
            cJSON_AddNumberToObject(dg, "dir_mean", dir_mean);
            cJSON_AddNumberToObject(dg, "dir_share", r2(dir_share));
            cJSON_AddNumberToObject(dg, "dir_mode", dir_mode);
            if (weighted) {
                cJSON_AddNumberToObject(dg, "dir_wind_n", w_n);
                cJSON_AddNumberToObject(dg, "dir_w_mean", w_mean);
            }
        }
        cJSON_AddBoolToObject(j, "vane_calibrated", sensors_vane_calibrated());
        cJSON_AddNumberToObject(j, "wind_direction", dir_deg);
        // Calm: wind_direction is the last measured one, this many seconds old
        // (-1: none since boot). Only sent when the weighting ran.
        if (weighted) {
            cJSON_AddBoolToObject(j, "wind_calm", calm);
            cJSON_AddNumberToObject(j, "wind_dir_share", r2(w_share));
            if (calm) cJSON_AddNumberToObject(j, "wind_dir_age_s", w_age);
        }
        cJSON_AddStringToObject(j, "wind_direction_label", sensors_dir_label(dir_deg));
        cJSON_AddNumberToObject(j, "vane_mv", s.vane_mv);
        cJSON_AddNumberToObject(j, "rain", r2(pc.rain_tips * RAIN_IN_PER_TIP));
        cJSON_AddNumberToObject(j, "rain_tips", pc.rain_tips);
        {
            uint32_t gap_ms, age_ms;
            uint32_t ntips = pulses_rain_timing(&gap_ms, &age_ms);
            float now_in_h = 0;
            if (ntips >= 2 && gap_ms > 0 && gap_ms <= RAIN_NOW_MAX_MS && age_ms < RAIN_NOW_MAX_MS)
                now_in_h = RAIN_IN_PER_TIP * 3600000.0f / (float)(gap_ms > age_ms ? gap_ms : age_ms);
            cJSON_AddNumberToObject(j, "rain_rate_now", r2(now_in_h));
            cJSON_AddNumberToObject(j, "rain_gap_s", ntips >= 2 ? round(gap_ms / 100.0) / 10.0 : -1);
            cJSON_AddNumberToObject(j, "rain_age_s", ntips >= 1 ? round(age_ms / 1000.0) : -1);
        }
        cJSON_AddStringToObject(j, "moisture", s.wet ? "wet" : "dry");
        cJSON_AddNumberToObject(j, "ldr", round(s.lux));
        cJSON_AddNumberToObject(j, "uv", r2(s.uv_index_main));   // midday sensor (0.9.4)
        cJSON_AddNumberToObject(j, "uv1", r2(s.uv_index[0]));
        cJSON_AddNumberToObject(j, "uv2", r2(s.uv_index[1]));
        cJSON_AddNumberToObject(j, "uv3", r2(s.uv_index[2]));
        // Raw mV per facing (0.9.4, issue #55): where the sun is, for blinds.
        // Relative between sides; no UV-index formula or offset applied.
        cJSON_AddNumberToObject(j, "uv_sunrise_mv", s.uv_mv[UV_SUNRISE]);
        cJSON_AddNumberToObject(j, "uv_midday_mv", s.uv_mv[UV_MIDDAY]);
        cJSON_AddNumberToObject(j, "uv_sunset_mv", s.uv_mv[UV_SUNSET]);
        cJSON_AddNumberToObject(j, "battery", r2(s.battery_v));
        cJSON_AddBoolToObject(j, "charging_enabled", charge_enabled());
        cJSON_AddNumberToObject(j, "charge_on_in_s", charge_on_in_s());   // 0.9.6: -1 = still too cold
        cJSON_AddBoolToObject(j, "low_battery_mode", low_batt);
        cJSON_AddNumberToObject(j, "interval", interval);
        cJSON_AddNumberToObject(j, "low_batt_mv", st->low_batt_mv);
        cJSON_AddNumberToObject(j, "low_batt_interval", st->low_batt_interval_s);
        cJSON_AddNumberToObject(j, "poll_period", st->poll_period_s);
        cJSON_AddStringToObject(j, "ota_requested", st->ota_version);
        cJSON_AddStringToObject(j, "firmware_version", esp_app_get_description()->version);
        cJSON_AddStringToObject(j, "reset_reason", reset_reason());
        cJSON_AddNumberToObject(j, "uptime", (double)((esp_timer_get_time() - boot_us) / 1000000));
        if (attached) {
            char r[8]; snprintf(r, sizeof r, "0x%04x", rloc);
            cJSON_AddStringToObject(j, "rloc16", r);
            cJSON_AddNumberToObject(j, "parent_rssi", rssi);
        }
        char *json = cJSON_PrintUnformatted(j);
        // Boot log to weatherstation/log (retained) with the first delivered
        // report after each boot: the only way to see it on the roof.
        static bool log_sent;
        static char logcopy[LOGBUF_SIZE + 1];
        if (!log_sent) {
            logbuf_copy(logcopy, sizeof logcopy);
            mqtt_report_set_extra("weatherstation/log", logcopy);
        }
        thread_net_fast_poll(true);           // the exchange, then back to the slow poll
        bool delivered = report_send(json, attached);
        sensors_mux_hold(false);   // any live session is over: never leave the box powered
        pulses_gap_log(false);
        if (delivered && !log_sent) { log_sent = true; mqtt_report_set_extra(NULL, NULL); }
        carry = delivered ? (pulse_counts_t){ 0 } : pc;
        cJSON_free(json);
        cJSON_Delete(j);

#if CONFIG_WS_REACH_AT_BOOT
        // M4a: until the transport is chosen, probe wyse once after joining
        // so one flash answers the reachability question too.
        static bool probed;
        if (attached && !probed) { probed = true; vTaskDelay(pdMS_TO_TICKS(5000)); reach_probe_all(); }
#endif
        // A new image is confirmed once it has delivered a report over MQTT.
        // If it can't within 10 minutes, reboot: the bootloader then rolls
        // back to the previous image.
        if (delivered && ota_pending_verify()) ota_mark_valid();
        ota_maybe_check(attached);
        thread_net_fast_poll(false);
        thread_net_set_poll_period(settings_get()->poll_period_s * 1000u);
        pulses_set_anemometer(settings_get()->anemometer);

        // The report session may have brought new settings from HA: wait
        // with those.
        interval = report_interval(settings_get(), low_batt);
        if (ota_pending_verify() && esp_timer_get_time() - boot_us > 10LL * 60 * 1000000) {
            ESP_LOGE(TAG, "new image never reached the network: rebooting to roll back");
            esp_restart();
        }

        status_led_set(false);
        // Wait for the next report. Not attached yet: retry sooner, so the
        // first report and OTA check don't wait a whole interval.
        if (attached) {
            vTaskDelay(pdMS_TO_TICKS(interval * 1000));   // one long sleep, no 1 s wake-ups
        } else {
            for (int i = 0; i < 15 && !thread_net_info(&rloc, &rssi); i++) vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}
