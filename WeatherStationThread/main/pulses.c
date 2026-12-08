// Pulse counting, see pulses.h. The counting runs on the LP core
// (ulp/main.c, PLAN.md M3) so it continues while the HP core sleeps; this
// file loads that program and turns its running totals into per-report counts.
// Lockouts (1 ms wind, 2 s rain, from the 2026-12-05 bench test) live in
// pulse_pins.h.
#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ulp_lp_core.h"
#include "ulp_lp_core_lp_timer_shared.h"
#include "ulp_main.h"
#include "board.h"
#include "pulse_pins.h"
#include "pulses.h"

static_assert(WS_WIND_PIN == PIN_WIND_PULSE, "pulse_pins.h and board.h disagree on the wind pin");
static_assert(WS_RAIN_PIN == PIN_RAIN_PULSE, "pulse_pins.h and board.h disagree on the rain pin");

extern const uint8_t ulp_main_bin_start[] asm("_binary_ulp_main_bin_start");
extern const uint8_t ulp_main_bin_end[] asm("_binary_ulp_main_bin_end");

static const char *TAG = "pulses";
static uint32_t s_wind_prev, s_rain_prev;
static int64_t s_taken_at;
static bool s_anemo_on, s_wind_valid;
static uint32_t s_lp_restarts;
static esp_err_t s_lp_load_err, s_lp_run_err;
static int s_lp_mode;            // 0 = not running, 1 = first try, 2 = second try

static bool lp_try(int settle_ms)
{
    ulp_lp_core_stop();
    vTaskDelay(pdMS_TO_TICKS(settle_ms));
    s_lp_load_err = ulp_lp_core_load_binary(ulp_main_bin_start, ulp_main_bin_end - ulp_main_bin_start);
    if (s_lp_load_err != ESP_OK) { ESP_LOGE(TAG, "LP load: %s", esp_err_to_name(s_lp_load_err)); return false; }
    ulp_lp_core_cfg_t cfg = { .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU };
    s_lp_run_err = ulp_lp_core_run(&cfg);
    if (s_lp_run_err != ESP_OK) { ESP_LOGE(TAG, "LP run: %s", esp_err_to_name(s_lp_run_err)); return false; }
    for (int i = 0; i < 200 && !ulp_running; i++) vTaskDelay(pdMS_TO_TICKS(1));
    return ulp_running;
}

static void lp_input(gpio_num_t pin)
{
    // External pulls on the protoboard (1M up on wind, 1M down on rain);
    // internal ones off.
    ESP_ERROR_CHECK(rtc_gpio_init(pin));
    ESP_ERROR_CHECK(rtc_gpio_set_direction(pin, RTC_GPIO_MODE_INPUT_ONLY));
    ESP_ERROR_CHECK(rtc_gpio_pullup_dis(pin));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(pin));
}

// The anemometer runs from GPIO6, not the 3V3 rail, so HA can switch it off
// (it draws 0.1-1.2 mA in sleep, PLAN.md M7). On at boot, before the counter
// starts, so any power-up glitch on its output isn't counted.
static void anemometer_power(int on)
{
    gpio_hold_dis(PIN_ANEMO_PWR);
    gpio_set_level(PIN_ANEMO_PWR, on);
    gpio_hold_en(PIN_ANEMO_PWR);
}

// Load and start the LP-core counter. Stop it first: a software restart
// (every OTA update) resets the HP core but not the LP core, which keeps
// running the previous image's program; loading over a running program can
// leave it hung. Found 2026-12-07 on the roof: 0.7.2 reported
// lp_running = false after an OTA restart, and no wind had been counted
// since the move (cups turning).
// If it doesn't start, try once more after a longer pause, and record which
// worked (diagnostics, 0.7.4). (The C6 has no LP ROM, so there's no
// "skip the ROM" variant to try.)
static void lp_start(void)
{
    s_lp_mode = lp_try(2) ? 1 : lp_try(50) ? 2 : 0;
    if (!s_lp_mode) ESP_LOGE(TAG, "LP-core counter didn't start (load %s, run %s)",
                             esp_err_to_name(s_lp_load_err), esp_err_to_name(s_lp_run_err));
    else ESP_LOGI(TAG, "LP-core counter running (%s, LP timer %lu ticks/s)",
                  s_lp_mode == 1 ? "first try" : "second try", (unsigned long)ulp_ticks_per_s);
    // Fresh program: totals start at 0.
    s_wind_prev = ulp_wind_count;
    s_rain_prev = ulp_rain_count;
}

void pulses_init(void)
{
    gpio_set_level(PIN_ANEMO_PWR, 1);
    // Input too, so pulses_diag() can read the real pin level back.
    gpio_config_t o = { .pin_bit_mask = BIT64(PIN_ANEMO_PWR), .mode = GPIO_MODE_INPUT_OUTPUT };
    ESP_ERROR_CHECK(gpio_config(&o));
    anemometer_power(1);
    s_anemo_on = s_wind_valid = true;
    vTaskDelay(pdMS_TO_TICKS(20));

    lp_input(PIN_WIND_PULSE);
    lp_input(PIN_RAIN_PULSE);
    lp_start();
    s_taken_at = esp_timer_get_time();
}

void pulses_take(pulse_counts_t *c)
{
    // Self-repair: if the counter isn't running, restart it (this span's
    // counts are lost either way; the restart count is in the report).
    if (!ulp_running) {
        s_lp_restarts++;
        ESP_LOGE(TAG, "LP-core counter not running: restarting it (%lu)", (unsigned long)s_lp_restarts);
        lp_start();
    }
    int64_t now = esp_timer_get_time();
    // The LP core only increments the totals, so differences are race-free
    // (and wrap correctly). The shortest gap is read, then cleared: an edge
    // landing between the two loses one gap sample, which doesn't matter.
    uint32_t w = ulp_wind_count, r = ulp_rain_count;
    uint32_t shortest = ulp_wind_shortest_ticks;
    ulp_wind_shortest_ticks = 0;
    c->wind_max3s = ulp_wind_max3s;
    ulp_wind_max3s = 0;
    c->wind_max5s = ulp_wind_max5s;
    ulp_wind_max5s = 0;
    // Last 2 minutes (ASOS average): bins cur-11 .. cur, the current one partial.
    {
        uint32_t tps = ulp_ticks_per_s ? ulp_ticks_per_s : 1;
        uint64_t lp_now = ulp_lp_core_lp_timer_get_cycle_count();
        uint64_t bin_ticks = (uint64_t)tps * 10;
        uint32_t cur = (uint32_t)(lp_now / bin_ticks);
        const volatile uint32_t *no = (const volatile uint32_t *)&ulp_bin_no;
        const volatile uint16_t *cnt = (const volatile uint16_t *)&ulp_bin_cnt;
        uint32_t sum = 0;
        bool sane = true;
        for (int i = 0; i < 12; i++) {
            uint32_t b = no[i];
            if (b > cur) sane = false;               // LP and HP clocks disagree: don't use it
            else if (cur - b < 12) sum += cnt[i];
        }
        uint32_t ms = 110000 + (uint32_t)((lp_now - (uint64_t)cur * bin_ticks) * 1000 / tps);
        c->wind2_pulses = sum;
        c->wind2_ms = sane ? ms : 0;
    }
    c->wind_pulses = w - s_wind_prev;
    c->rain_tips = r - s_rain_prev;
    s_wind_prev = w;
    s_rain_prev = r;
    uint32_t tps = ulp_ticks_per_s ? ulp_ticks_per_s : 1;
    c->wind_shortest_us = shortest ? (uint32_t)((uint64_t)shortest * 1000000 / tps) : 0;
    c->elapsed_ms = (uint32_t)((now - s_taken_at) / 1000);
    s_taken_at = now;
    c->wind_valid = s_wind_valid;
    s_wind_valid = s_anemo_on;
}

void pulses_set_anemometer(bool on)
{
    if (on == s_anemo_on) return;
    anemometer_power(on);
    s_anemo_on = on;
    if (on) {
        // Start the wind span now: skip anything counted while it was off
        // or while it powers up.
        vTaskDelay(pdMS_TO_TICKS(20));
        s_wind_prev = ulp_wind_count;
        ulp_wind_shortest_ticks = 0;
        ulp_wind_max3s = 0;
        ulp_wind_max5s = 0;
        s_taken_at = esp_timer_get_time();
        s_wind_valid = true;
    } else {
        s_wind_valid = false;
    }
    ESP_LOGI(TAG, "anemometer %s", on ? "on" : "off");
}

bool pulses_anemometer_on(void) { return s_anemo_on; }

void pulses_diag(pulse_diag_t *d)
{
    d->wind_total = ulp_wind_count;
    d->rain_total = ulp_rain_count;
    d->lp_running = ulp_running;
    d->lp_restarts = s_lp_restarts;
    d->lp_mode = s_lp_mode;
    d->lp_load_err = s_lp_load_err;
    d->lp_run_err = s_lp_run_err;
    d->wind_pin = rtc_gpio_get_level(PIN_WIND_PULSE);
    d->anemo_pwr_pin = gpio_get_level(PIN_ANEMO_PWR);
    d->wind_rejected = ulp_wind_rejected;
    d->wind_pin_high = ulp_wind_pin_high;
}

static uint32_t s_gap_tail;

void pulses_gap_log(bool on)
{
    if (on == (ulp_gap_log_on != 0)) return;
    if (on) s_gap_tail = ulp_gap_head;
    ulp_gap_log_on = on;
    ESP_LOGI(TAG, "wind gap log %s", on ? "on" : "off");
}

int pulses_gap_drain(uint16_t *out, int max, uint32_t *lost, uint32_t *ticks_per_s)
{
    // The LP core writes an entry before bumping gap_head, so everything
    // below head is complete; entries more than a ring behind were overwritten.
    const volatile uint16_t *ring = (const volatile uint16_t *)&ulp_gap_log;
    const uint32_t N = 256;               // GAP_LOG_N in ulp/main.c
    uint32_t head = ulp_gap_head;
    *lost = 0;
    if (head - s_gap_tail > N) { *lost = head - s_gap_tail - N; s_gap_tail = head - N; }
    int n = 0;
    while (s_gap_tail != head && n < max) out[n++] = ring[s_gap_tail++ % N];
    if (s_gap_tail != head) { *lost += head - s_gap_tail; s_gap_tail = head; }
    *ticks_per_s = ulp_ticks_per_s;
    return n;
}

uint32_t pulses_rain_timing(uint32_t *gap_ms, uint32_t *age_ms)
{
    // Three LP words that change together (at most every 2 s): read them
    // until two reads in a row agree, so a tip landing mid-read can't mix
    // old and new values.
    uint32_t n, last, prev;
    for (;;) {
        n = ulp_rain_count; last = ulp_rain_last_ms; prev = ulp_rain_prev_ms;
        if (n == ulp_rain_count && last == ulp_rain_last_ms && prev == ulp_rain_prev_ms) break;
    }
    uint32_t tps = ulp_ticks_per_s ? ulp_ticks_per_s : 1;
    uint32_t now = (uint32_t)(ulp_lp_core_lp_timer_get_cycle_count() * 1000 / tps);
    *gap_ms = n >= 2 ? last - prev : 0;      // unsigned: correct across the ~49-day ms wrap
    *age_ms = n >= 1 ? now - last : 0;
    return n;
}

uint32_t pulses_wind_total(void) { return ulp_wind_count; }
uint32_t pulses_wind_rejected(void) { return ulp_wind_rejected; }
