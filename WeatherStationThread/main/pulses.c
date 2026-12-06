// Pulse counting, see pulses.h. Lockouts from the bench test (PLAN.md M3):
//   rain: the reed closes twice per tip, 50-100 ms apart -> ignore edges for
//         2 s after a counted one (tips are seconds apart even in a downpour).
//   wind: 1 ms (raw edges ran ~1.4x counted on the bench; revisit in M3).
#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "board.h"
#include "pulses.h"

#define WIND_LOCKOUT_US 1000
#define RAIN_LOCKOUT_US 2000000

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_wind, s_rain, s_wind_shortest;
static int64_t s_wind_last, s_rain_last, s_taken_at;

static void IRAM_ATTR wind_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_mux);
    int64_t gap = now - s_wind_last;
    if (s_wind_last == 0 || gap >= WIND_LOCKOUT_US) {
        if (s_wind_last && s_wind && (s_wind_shortest == 0 || gap < s_wind_shortest)) s_wind_shortest = (uint32_t)gap;
        s_wind++;
        s_wind_last = now;
    }
    portEXIT_CRITICAL_ISR(&s_mux);
}

static void IRAM_ATTR rain_isr(void *arg)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&s_mux);
    if (s_rain_last == 0 || now - s_rain_last >= RAIN_LOCKOUT_US) {
        s_rain++;
        s_rain_last = now;
    }
    portEXIT_CRITICAL_ISR(&s_mux);
}

void pulses_init(void)
{
    // External pulls on the protoboard: 1M up on wind (NPN pulls low), 1M down
    // on rain (reed closes to 3V3). Internal pulls stay off.
    gpio_config_t c = { .pin_bit_mask = BIT64(PIN_WIND_PULSE), .mode = GPIO_MODE_INPUT,
                        .intr_type = GPIO_INTR_NEGEDGE };
    ESP_ERROR_CHECK(gpio_config(&c));
    c.pin_bit_mask = BIT64(PIN_RAIN_PULSE);
    c.intr_type = GPIO_INTR_POSEDGE;
    ESP_ERROR_CHECK(gpio_config(&c));
    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_WIND_PULSE, wind_isr, NULL));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_RAIN_PULSE, rain_isr, NULL));
    s_taken_at = esp_timer_get_time();
}

void pulses_take(pulse_counts_t *c)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    c->wind_pulses = s_wind;
    c->wind_shortest_us = s_wind_shortest;
    c->rain_tips = s_rain;
    s_wind = s_rain = s_wind_shortest = 0;
    s_wind_last = 0;                 // a gap across reports isn't a gust
    portEXIT_CRITICAL(&s_mux);
    c->elapsed_ms = (uint32_t)((now - s_taken_at) / 1000);
    s_taken_at = now;
}
