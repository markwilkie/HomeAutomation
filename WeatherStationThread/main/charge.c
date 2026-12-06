// Charge switch, see charge.h. Default on: the 100K pull-up keeps charging if
// firmware hangs (fail-safe accepted by Mark 2026-11-16). The pin is held so it
// keeps its level through sleep (PLAN.md power §5).
#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "board.h"
#include "charge.h"

static const char *TAG = "charge";
static bool s_on = true;

static void apply(void)
{
    gpio_hold_dis(PIN_CHARGE_EN);
    gpio_set_level(PIN_CHARGE_EN, s_on);
    gpio_hold_en(PIN_CHARGE_EN);
}

void charge_init(void)
{
    gpio_set_level(PIN_CHARGE_EN, 1);
    gpio_config_t c = { .pin_bit_mask = BIT64(PIN_CHARGE_EN), .mode = GPIO_MODE_OUTPUT };
    ESP_ERROR_CHECK(gpio_config(&c));
    apply();
}

void charge_update(bool temp_valid, float temp_c)
{
    if (!temp_valid) return;
    bool was = s_on;
    if (s_on && temp_c < CONFIG_WS_CHARGE_OFF_C) s_on = false;
    else if (!s_on && temp_c > CONFIG_WS_CHARGE_ON_C) s_on = true;
    if (s_on != was) ESP_LOGI(TAG, "%.1f C: charging %s", temp_c, s_on ? "ON" : "OFF (too cold)");
    apply();
}

bool charge_enabled(void) { return s_on; }
