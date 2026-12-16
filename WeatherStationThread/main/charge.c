// Charge switch, see charge.h. Default on: the 100K pull-up keeps charging if
// firmware hangs (fail-safe accepted by Mark 2026-11-16). The pin is held so it
// keeps its level through sleep (PLAN.md power §5).
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "board.h"
#include "charge.h"

#define OFF_C   (CONFIG_WS_CHARGE_OFF_DECI_C / 10.0f)
#define ON_C    (CONFIG_WS_CHARGE_ON_DECI_C / 10.0f)
#define HOLD_US (CONFIG_WS_CHARGE_ON_HOLD_MIN * 60LL * 1000000LL)

static const char *TAG = "charge";
static bool s_on = true;
static bool s_decided;        // false until the first good reading after boot
static int64_t s_warm_since;  // esp_timer µs since the air has been above ON_C; 0 = not warm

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

// 0.9.6 (Mark 2026-12-16): off below OFF_C (34 F); back on only after the air
// has stayed above ON_C (40 F) for HOLD (2 h), so a sunny cold morning can't
// charge a cell that is still at the night's temperature (the box lags the
// air). A failed BME280 read restarts the hold (no proof it stayed warm) and
// otherwise keeps the state. After boot the history is unknown: charging stays
// on only if the first good reading is already above ON_C, else off with the
// hold starting from scratch.
void charge_update(bool temp_valid, float temp_c)
{
    bool was = s_on;
    int64_t now = esp_timer_get_time();
    if (!temp_valid) {
        s_warm_since = 0;
        return;
    }
    if (temp_c > ON_C) {
        if (!s_warm_since) s_warm_since = now;
    } else {
        s_warm_since = 0;
    }
    if (!s_decided) {
        s_decided = true;
        s_on = temp_c > ON_C;
    } else if (s_on && temp_c < OFF_C) {
        s_on = false;
    } else if (!s_on && s_warm_since && now - s_warm_since >= HOLD_US) {
        s_on = true;
    }
    if (s_on != was) ESP_LOGI(TAG, "%.1f C: charging %s", temp_c, s_on ? "ON" : "OFF (too cold)");
    apply();
}

bool charge_enabled(void) { return s_on; }

int charge_on_in_s(void)
{
    if (s_on) return 0;
    if (!s_warm_since) return -1;
    int64_t left = HOLD_US - (esp_timer_get_time() - s_warm_since);
    return left > 0 ? (int)(left / 1000000LL) : 0;
}
