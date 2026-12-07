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

void pulses_init(void)
{
    gpio_set_level(PIN_ANEMO_PWR, 1);
    gpio_config_t o = { .pin_bit_mask = BIT64(PIN_ANEMO_PWR), .mode = GPIO_MODE_OUTPUT };
    ESP_ERROR_CHECK(gpio_config(&o));
    anemometer_power(1);
    s_anemo_on = s_wind_valid = true;
    vTaskDelay(pdMS_TO_TICKS(20));

    lp_input(PIN_WIND_PULSE);
    lp_input(PIN_RAIN_PULSE);
    ESP_ERROR_CHECK(ulp_lp_core_load_binary(ulp_main_bin_start, ulp_main_bin_end - ulp_main_bin_start));
    ulp_lp_core_cfg_t cfg = { .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU };
    ESP_ERROR_CHECK(ulp_lp_core_run(&cfg));
    for (int i = 0; i < 100 && !ulp_running; i++) vTaskDelay(pdMS_TO_TICKS(1));
    if (!ulp_running) ESP_LOGE(TAG, "LP-core counter didn't start");
    else ESP_LOGI(TAG, "LP-core counter running (LP timer %lu ticks/s)", (unsigned long)ulp_ticks_per_s);
    s_wind_prev = ulp_wind_count;
    s_rain_prev = ulp_rain_count;
    s_taken_at = esp_timer_get_time();
}

void pulses_take(pulse_counts_t *c)
{
    int64_t now = esp_timer_get_time();
    // The LP core only increments the totals, so differences are race-free
    // (and wrap correctly). The shortest gap is read, then cleared: an edge
    // landing between the two loses one gap sample, which doesn't matter.
    uint32_t w = ulp_wind_count, r = ulp_rain_count;
    uint32_t shortest = ulp_wind_shortest_ticks;
    ulp_wind_shortest_ticks = 0;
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
        s_taken_at = esp_timer_get_time();
        s_wind_valid = true;
    } else {
        s_wind_valid = false;
    }
    ESP_LOGI(TAG, "anemometer %s", on ? "on" : "off");
}

bool pulses_anemometer_on(void) { return s_anemo_on; }
