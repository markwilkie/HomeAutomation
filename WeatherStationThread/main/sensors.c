// Station sensors, see sensors.h. Wiring checked on the FireBeetle bench
// 2026-12-05 (PLAN.md M7 "Bench test").
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "board.h"
#include "bme280.h"
#include "pulses.h"
#include "sensors.h"
#include "settings.h"

static const char *TAG = "sensors";
static i2c_master_bus_handle_t s_bus;
// The ADC and the vane/moisture power pin are shared by the report read, the
// live modes and the vane sampler task: one at a time.
static SemaphoreHandle_t s_lock;
static esp_pm_lock_handle_t s_pm;   // sampler: no light sleep during its read
static void vane_sampler_start(void);
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali[3];
static const adc_channel_t ADC_CHS[3] = { ADC_CH_WIND_DIR, ADC_CH_MUX, ADC_CH_BATTERY };
enum { A_VANE, A_MUX, A_BAT };

// Power-control outputs. Each has an external resistor that holds it "off"
// if the pin floats (GPIO1 100K down, GPIO21 100K up); hold them through sleep.
static void out_set(gpio_num_t pin, int level)
{
    gpio_hold_dis(pin);
    gpio_set_level(pin, level);
    gpio_hold_en(pin);
}

void sensors_init(void)
{
    gpio_set_level(PIN_VANE_PWR, 0);
    gpio_set_level(PIN_MUX_EN, 1);                  // active low: 1 = UV/LDR off
    gpio_config_t out = {
        .pin_bit_mask = BIT64(PIN_VANE_PWR) | BIT64(PIN_MUX_EN) | BIT64(PIN_MUX_SEL0) | BIT64(PIN_MUX_SEL1),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&out));
    out_set(PIN_VANE_PWR, 0);
    out_set(PIN_MUX_EN, 1);
    gpio_config_t in = { .pin_bit_mask = BIT64(PIN_MOISTURE), .mode = GPIO_MODE_INPUT };  // 1M pull-down on board
    ESP_ERROR_CHECK(gpio_config(&in));

    s_lock = xSemaphoreCreateMutex();
#if CONFIG_PM_ENABLE
    ESP_ERROR_CHECK(esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "vane", &s_pm));
#endif
    vane_sampler_start();

    i2c_master_bus_config_t b = {
        .i2c_port = -1, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
        // Light sleep powers the peripheral domain down (PLAN.md M5): let the
        // driver save and restore the I2C registers across it.
        .flags.allow_pd = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&b, &s_bus));
    bme280_init(s_bus);
}

// The ADC is set up for each read and released after, not once at boot:
// light sleep powers the peripheral domain down (PLAN.md M5) and the oneshot
// driver doesn't restore the ADC afterwards. Set up once at boot, every
// reading after the first sleep came back pinned at full scale (battery
// 8.19 V, LDR 100000 lux; 2026-12-06, 0.6.x).
static void adc_open(void)
{
    adc_oneshot_unit_init_cfg_t u = { .unit_id = ADC_UNIT_1 };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&u, &s_adc));
    adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    for (int i = 0; i < 3; i++) {
        ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHS[i], &c));
        adc_cali_curve_fitting_config_t cc = { .unit_id = ADC_UNIT_1, .chan = ADC_CHS[i],
                                               .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
        if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali[i]) != ESP_OK) s_cali[i] = NULL;
    }
}

static void adc_close(void)
{
    for (int i = 0; i < 3; i++) {
        if (s_cali[i]) adc_cali_delete_scheme_curve_fitting(s_cali[i]);
        s_cali[i] = NULL;
    }
    adc_oneshot_del_unit(s_adc);
    s_adc = NULL;
}

// Average of 16 reads in mV. The old code also rejected noisy sets
// (ADCHandler::readADC); PLAN.md M2 says port that only if the C6 is noisy.
static int adc_mv(int i)
{
    int sum = 0;
    for (int n = 0; n < 16; n++) {
        int raw = 0, mv = 0;
        adc_oneshot_read(s_adc, ADC_CHS[i], &raw);
        if (s_cali[i] && adc_cali_raw_to_voltage(s_cali[i], raw, &mv) == ESP_OK) sum += mv;
        else sum += raw * 3300 / 4095;
    }
    return sum / 16;
}

// Old ADCHandler::getUVIndex: 0.1-2.8 V -> 0-11. The old code then
// multiplied by 1.61 (no source anywhere); dropped in 0.9.4, it read ~2x
// the EPA forecast (issue #55). Still unverified against a clear day.
static float uv_index(int mv)
{
    float idx = ((mv / 1000.0f) - 0.1f) * 11.0f / 2.7f;
    return idx < 0 ? 0 : idx;
}

// Old ADCHandler::getIllum: LDR on top, 10K below, lux = 12.5e6 * R^-1.405.
static float ldr_lux(int mv)
{
    const float vref = 3300.0f;
    if (mv <= 0) return 0;
    if (mv >= vref) return 100000;
    float r = (vref - mv) / mv * 10000.0f;
    float lux = 12500000.0f * powf(r, -1.405f);
    return lux > 100000 ? 100000 : lux;
}

// Old WindRainHandler::calcWindDirection thresholds, converted from the old
// ESP32's raw counts to mV (x 3300/4095). The C6 ADC differs, so these are a
// starting point only: recalibrate on the roof with the vane_mv field (M2).
static int vane_degrees(int mv)
{
    static const struct { int upto_mv, deg; } T[] = {
        { 10, 0 }, { 266, 45 }, { 649, 90 }, { 1076, 135 }, { 1507, 180 },
        { 1854, 225 }, { 2444, 270 }, { 3015, 315 },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (mv <= T[i].upto_mv) return T[i].deg;
    return 0;
}

bool sensors_vane_calibrated(void)
{
    const int *c = settings_get()->vane_cal;
    for (int i = 0; i < 8; i++) if (c[i] <= 0) return false;
    return true;
}

// Direction from mV: with HA's calibration (vane mV recorded pointing N, NE,
// ... NW on the roof), the nearest recorded value wins; that needs no
// assumption about the order of the values. The calibration is taken with
// real compass points, so it includes north: no mounting offset. Without it,
// the old table plus CONFIG_WS_WIND_DIR_OFFSET.
static int vane_direction(int mv)
{
    if (sensors_vane_calibrated()) {
        const int *c = settings_get()->vane_cal;
        int best = 0;
        for (int i = 1; i < 8; i++) if (abs(mv - c[i]) < abs(mv - c[best])) best = i;
        return best * 45;
    }
    int deg = (vane_degrees(mv) + CONFIG_WS_WIND_DIR_OFFSET) % 360;
    return deg < 0 ? deg + 360 : deg;
}

const char *sensors_dir_label(int deg)
{
    static const char *L[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return L[((deg + 22) % 360) / 45];
}

// Magnus formula, b = 17.62, c = 243.12 (what the old BME280 library's
// EnvironmentCalculations::DewPoint uses).
static float dew_point(float t, float rh)
{
    if (rh <= 0) return NAN;
    float g = logf(rh / 100.0f) + 17.62f * t / (243.12f + t);
    return 243.12f * g / (17.62f - g);
}

// NOAA heat index (Rothfusz regression with the NWS adjustments), in C.
static float heat_index(float t, float rh)
{
    float f = t * 9 / 5 + 32;
    float hi = 0.5f * (f + 61.0f + (f - 68.0f) * 1.2f + rh * 0.094f);
    if ((hi + f) / 2 >= 80) {
        hi = -42.379f + 2.04901523f * f + 10.14333127f * rh - 0.22475541f * f * rh - 0.00683783f * f * f
             - 0.05481717f * rh * rh + 0.00122874f * f * f * rh + 0.00085282f * f * rh * rh
             - 0.00000199f * f * f * rh * rh;
        if (rh < 13 && f >= 80 && f <= 112) hi -= (13 - rh) / 4 * sqrtf((17 - fabsf(f - 95)) / 17);
        else if (rh > 85 && f >= 80 && f <= 87) hi += (rh - 85) / 10 * (87 - f) / 5;
    }
    return (hi - 32) * 5 / 9;
}

static bool s_mux_hold;

// Mux channels, ADC open and EN already low. Ends on the LDR channel.
static void mux_read(sensor_data_t *d, int settle_ms)
{
    // Mux: EN low powers the UV/LDR sensors (PNP). Channel = SEL1:SEL0; the
    // old code's order: 3 (both high) = LDR, 0 = UV1, 2 = UV2, 1 = UV3.
    // settle_ms per channel (100 in reports, as the old code did).
    static const int UV_CH[3] = { 0, 2, 1 };
    for (int i = 0; i < 4; i++) {
        int ch = i < 3 ? UV_CH[i] : 3;
        gpio_set_level(PIN_MUX_SEL0, ch & 1);
        gpio_set_level(PIN_MUX_SEL1, ch >> 1);
        vTaskDelay(pdMS_TO_TICKS(settle_ms));
        int mv = adc_mv(A_MUX);
        if (i < 3) d->uv_mv[i] = mv; else d->ldr_mv = mv;
    }
    // Still on the LDR channel: is anything driving the line? (0.7.7, all
    // four channels read ~0 on the roof, 2026-12-07.) The internal pulls
    // (~45K) shift a driven reading a little; an undriven line goes to the rail.
    gpio_pullup_en(PIN_MUX_COMMON);
    vTaskDelay(pdMS_TO_TICKS(10));
    d->mux_pu_mv = adc_mv(A_MUX);
    gpio_pullup_dis(PIN_MUX_COMMON);
    gpio_pulldown_en(PIN_MUX_COMMON);
    vTaskDelay(pdMS_TO_TICKS(10));
    d->mux_pd_mv = adc_mv(A_MUX);
    gpio_pulldown_dis(PIN_MUX_COMMON);
    for (int i = 0; i < 3; i++) d->uv_index[i] = uv_index(d->uv_mv[i]);
    // Headline UV = the midday-facing sensor (0.9.4). The max of three let a
    // sensor tilted toward a low sun stand in for the index.
    d->uv_index_main = d->uv_index[UV_MIDDAY];
    d->lux = ldr_lux(d->ldr_mv);
}

void sensors_read(sensor_data_t *d)
{
    memset(d, 0, sizeof *d);

    int32_t t, h; uint32_t p;
    if (!bme280_present()) bme280_init(s_bus);
    d->bme_ok = bme280_read(&t, &p, &h);
    if (d->bme_ok) {
        d->temp_c = t / 100.0f;
        d->pressure_hpa = p / 100.0f;
        d->humidity_pct = h / 1000.0f;            // uncapped, may exceed 100 (#54)
        d->humidity_raw = bme280_raw_humidity();
        // Dew point and heat index need a physical RH: cap at 100 for them.
        float rh = d->humidity_pct > 100.0f ? 100.0f : d->humidity_pct;
        d->dew_point_c = dew_point(d->temp_c, rh);
        d->heat_index_c = heat_index(d->temp_c, rh);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    adc_open();

    // Vane and moisture share GPIO1's switched power: on only for the read,
    // so the moisture traces don't corrode under DC (PLAN.md M2).
    out_set(PIN_VANE_PWR, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    d->vane_mv = adc_mv(A_VANE);
    d->wet = gpio_get_level(PIN_MOISTURE);
    out_set(PIN_VANE_PWR, 0);
    d->wind_dir_deg = vane_direction(d->vane_mv);
    d->wind_dir_label = sensors_dir_label(d->wind_dir_deg);

    out_set(PIN_MUX_EN, 0);
    mux_read(d, 100);
    out_set(PIN_MUX_EN, s_mux_hold ? 0 : 1);

#if HAS_BATTERY_SENSE
    d->battery_v = adc_mv(A_BAT) * 2 / 1000.0f * CONFIG_WS_BATTERY_CAL_PERMILLE / 1000.0f;
#endif
    adc_close();
    xSemaphoreGive(s_lock);
    ESP_LOGD(TAG, "vane %d mV, ldr %d mV, uv %d/%d/%d mV", d->vane_mv, d->ldr_mv,
             d->uv_mv[0], d->uv_mv[1], d->uv_mv[2]);
}

// Vane alone: power on, 5 ms settle (as in the report read the roof
// calibration was taken with), 16 reads, power off. Caller holds s_lock.
static int vane_mv_locked(void)
{
    out_set(PIN_VANE_PWR, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    adc_open();
    int mv = adc_mv(A_VANE);
    adc_close();
    out_set(PIN_VANE_PWR, 0);
    return mv;
}

void sensors_read_vane(int *mv, int *deg, const char **label)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *mv = vane_mv_locked();
    xSemaphoreGive(s_lock);
    *deg = vane_direction(*mv);
    *label = sensors_dir_label(*deg);
}

// ---- Averaged direction (0.9.0, Mark 2026-12-10) ----
// ASOS method: the vane read every 5 s, direction = the vector mean of the
// last 2 minutes' 24 readings (unit vectors, not weighted by speed). Until
// 0.8.2 the report sent one 5 ms snapshot, which jumped between positions in
// gusty wind. Each read wakes the HP core (~6 ms awake, a few hundred uA
// through the vane): ~0.01-0.03 mA average (PLAN.md M8, estimate). Paused in
// low-battery mode (sensors_vane_sampling).
#define VANE_SAMPLE_MS  5000
#define VANE_AVG_MS     120000
#define VANE_RING       24
#define VANE_MIN_N      6        // fewer in the window (just booted, paused): use the snapshot
// Speed-weighted direction (0.9.6, Mark 2026-12-16): each reading also keeps
// the mean wind of its own 5 s, from the anemometer's running pulse count.
// kn < 0 = no speed for it (anemometer off, or the first reading after boot).
#define KN_PER_PULSE_HZ (3.4017f / 20.0f)  // = station.c KN_PER_REV_S / PULSES_PER_REV
#define VANE_CALM_KN    0.5f     // a reading below this doesn't count: the vane isn't being pushed (Mark)
#define VANE_MIN_WIND_N 4        // fewer measurable readings (20 s) in the window = calm
static struct { int64_t t_us; int16_t deg; float kn; } s_ring[VANE_RING];
static int s_ring_i;
static uint32_t s_prev_pulses;
static int64_t s_prev_pulses_us;
static int s_last_wind_deg = -1;   // last speed-weighted direction, for calm reports
static int64_t s_last_wind_us;
static volatile bool s_sampling = true;

static void vane_sampler(void *arg)
{
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(VANE_SAMPLE_MS));
        if (!s_sampling) continue;
        if (s_pm) esp_pm_lock_acquire(s_pm);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int mv = vane_mv_locked();
        int64_t t = esp_timer_get_time();
        uint32_t p = pulses_wind_total();
        float kn = -1;
        // p < prev: the LP counter was restarted (pulses_take self-repair); skip that reading.
        if (pulses_anemometer_on() && s_prev_pulses_us && t > s_prev_pulses_us && p >= s_prev_pulses)
            kn = (float)(p - s_prev_pulses) * KN_PER_PULSE_HZ / ((t - s_prev_pulses_us) / 1e6f);
        if (kn > 150) kn = -1;      // implausible (counter glitch): no speed for this reading
        s_prev_pulses = p;
        s_prev_pulses_us = t;
        s_ring[s_ring_i].t_us = t;
        s_ring[s_ring_i].kn = kn;
        s_ring[s_ring_i].deg = (int16_t)vane_direction(mv);
        s_ring_i = (s_ring_i + 1) % VANE_RING;
        xSemaphoreGive(s_lock);
        if (s_pm) esp_pm_lock_release(s_pm);
    }
}

static void vane_sampler_start(void)
{
    xTaskCreate(vane_sampler, "vane", 3072, NULL, 2, NULL);
}

void sensors_vane_sampling(bool on) { s_sampling = on; }

// 0.9.2 (Mark 2026-12-14, issue #40): reports the primary direction, the
// 8-point most often read in the window, not the vector mean. Readings are
// already 8-point, so the mean of a wind flipping N/E reported NE, a point
// the vane hardly visited. Tie: the point nearer the vector mean.
int sensors_wind_dir_avg(int *deg, float *steadiness, int *mean, float *share)
{
    int64_t now = esp_timer_get_time();
    float sx = 0, sy = 0;
    int n = 0;
    int cnt[8] = {0};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < VANE_RING; i++) {
        if (!s_ring[i].t_us || now - s_ring[i].t_us > (VANE_AVG_MS + VANE_SAMPLE_MS / 2) * 1000LL) continue;
        float a = s_ring[i].deg * (float)M_PI / 180.0f;
        sx += sinf(a); sy += cosf(a); n++;
        cnt[((s_ring[i].deg + 22) % 360) / 45]++;
    }
    xSemaphoreGive(s_lock);
    if (n < VANE_MIN_N) return 0;
    int d = (int)lroundf(atan2f(sx, sy) * 180.0f / (float)M_PI);
    int m = (d % 360 + 360) % 360;
    int best = -1;
    for (int b = 0; b < 8; b++) {
        if (best < 0 || cnt[b] > cnt[best]) { best = b; continue; }
        if (cnt[b] == cnt[best]) {          // tie: nearer the mean (Mark, 2026-12-14)
            int db = abs(((b * 45 - m) % 360 + 540) % 360 - 180);
            int dk = abs(((best * 45 - m) % 360 + 540) % 360 - 180);
            if (db < dk) best = b;
        }
    }
    *deg = best * 45;
    *mean = m;
    *share = (float)cnt[best] / n;
    *steadiness = sqrtf(sx * sx + sy * sy) / n;
    return n;
}

// 0.9.6 (Mark 2026-12-16): the predominant direction, weighted by wind. Wind
// round the house is variable (topography): in near-calm air the vane drifts,
// and those readings counted as much as a 6 kn gust. Now a reading counts in
// proportion to its own 5-s wind, not at all below VANE_CALM_KN. Each point
// scores its weight plus half of each neighbour's, so a vane swinging N/NE in
// gusts settles on the stronger of the two instead of a stray third point;
// tie: the point nearer the weighted vector mean. Fewer than VANE_MIN_WIND_N
// measurable readings = calm: *deg is then the last measured direction
// (-1 if none since boot) and *age_s its age.
int sensors_wind_dir_weighted(int *deg, bool *calm, int *age_s, float *share, int *mean, int *n_wind)
{
    int64_t now = esp_timer_get_time();
    float w[8] = {0}, sx = 0, sy = 0, total = 0;
    int n = 0, nw = 0, speed_n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < VANE_RING; i++) {
        if (!s_ring[i].t_us || now - s_ring[i].t_us > (VANE_AVG_MS + VANE_SAMPLE_MS / 2) * 1000LL) continue;
        n++;
        if (s_ring[i].kn < 0) continue;
        speed_n++;
        if (s_ring[i].kn < VANE_CALM_KN) continue;
        float a = s_ring[i].deg * (float)M_PI / 180.0f, k = s_ring[i].kn;
        sx += k * sinf(a); sy += k * cosf(a); total += k; nw++;
        w[((s_ring[i].deg + 22) % 360) / 45] += k;
    }
    xSemaphoreGive(s_lock);
    // Not enough readings, or most have no speed (anemometer off): the caller
    // keeps the unweighted direction.
    if (n < VANE_MIN_N || speed_n < VANE_MIN_N) return 0;
    *n_wind = nw;
    if (nw < VANE_MIN_WIND_N) {
        *calm = true;
        *deg = s_last_wind_deg;
        *age_s = s_last_wind_deg < 0 ? -1 : (int)((now - s_last_wind_us) / 1000000LL);
        *share = 0;
        *mean = -1;
        return n;
    }
    int m = ((int)lroundf(atan2f(sx, sy) * 180.0f / (float)M_PI) % 360 + 360) % 360;
    int best = -1;
    float bs = 0;
    for (int b = 0; b < 8; b++) {
        float sc = w[b] + 0.5f * (w[(b + 7) % 8] + w[(b + 1) % 8]);
        if (best < 0 || sc > bs + 1e-4f) { best = b; bs = sc; continue; }
        if (sc > bs - 1e-4f) {              // tie: nearer the weighted mean
            int db = abs(((b * 45 - m) % 360 + 540) % 360 - 180);
            int dk = abs(((best * 45 - m) % 360 + 540) % 360 - 180);
            if (db < dk) { best = b; bs = sc; }
        }
    }
    *calm = false;
    *deg = best * 45;
    *age_s = 0;
    *share = w[best] / total;
    *mean = m;
    s_last_wind_deg = *deg;
    s_last_wind_us = now;
    return n;
}

void sensors_mux_hold(bool on)
{
    if (on == s_mux_hold) return;
    s_mux_hold = on;
    out_set(PIN_MUX_EN, on ? 0 : 1);
    ESP_LOGI(TAG, "sensor box %s", on ? "held on (test)" : "released");
}

void sensors_read_mux(sensor_data_t *d)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    adc_open();
    out_set(PIN_MUX_EN, 0);
    mux_read(d, 20);
    out_set(PIN_MUX_EN, s_mux_hold ? 0 : 1);
    adc_close();
    xSemaphoreGive(s_lock);
}
