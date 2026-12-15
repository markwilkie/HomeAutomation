// Wiring bench test (build.ps1 -Bench). Checks the protoboard harness one
// signal at a time, before any station code exists:
//   - prints one status line per second: input levels, wind/rain edge counts,
//     vane / mux / battery millivolts, BME280 reading;
//   - one-key commands on the console drive the outputs (h lists them).
// With no USB host at boot (battery or a charger only), it runs the charge
// switch test by itself: GPIO7 toggles every 10 s and the LED shows the state.
// Test steps and expected readings: PLAN.md M7 "Bench test".
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "board.h"
#include "status_led.h"
#include "bench_test.h"
#include "bme280.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#else
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#endif

static const char *TAG = "bench";

// ---------------------------------------------------------------- console
// All bench output goes through out(): with no one reading the port (monitor
// closed), a blocking write would freeze the loop for good -- the board then
// looks dead. out() waits at most 20 ms and drops the text instead.
static void out(const char *fmt, ...)
{
    char buf[640];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof buf) n = sizeof buf - 1;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_write_bytes(buf, n, pdMS_TO_TICKS(20));
#else
    uart_write_bytes(UART_NUM_0, buf, n);
#endif
}


// ---------------------------------------------------------------- counters
// Raw = every edge the GPIO sees. Counted = edges after a lockout, so a gap
// between the two shows contact bounce (the station firmware will debounce).
#define WIND_LOCKOUT_US   1000      // anemometer: >500 pulses/s is far beyond any real wind
// Rain: the magnet sometimes closes the reed twice in one tip (2026-12-05: 5
// tips -> 8 clean edges). Tips are very slow (Mark): at 10 in/h a 0.0204 in
// bucket tips about every 7 s, so a 2 s lockout can't eat a real tip.
#define RAIN_LOCKOUT_US 2000000

typedef struct {
    volatile uint32_t raw, counted;
    volatile int64_t last_us;           // last counted edge: the lockout runs from here
    int64_t lockout_us;
} counter_t;

static counter_t s_wind = { .lockout_us = WIND_LOCKOUT_US };
static counter_t s_rain = { .lockout_us = RAIN_LOCKOUT_US };
static volatile int64_t s_rain_flash_until;

// Every rain edge, for sizing the lockout: ms since the previous edge, and
// whether it counted. Printed by the main loop.
#define RAIN_LOG 16
static volatile struct { uint32_t gap_ms; bool counted; } s_rain_log[RAIN_LOG];
static volatile uint32_t s_rain_log_head;
static volatile int64_t s_rain_prev_edge_us;

static void IRAM_ATTR edge_isr(void *arg)
{
    counter_t *c = arg;
    int64_t now = esp_timer_get_time();
    c->raw++;
    bool counted = now - c->last_us >= c->lockout_us;
    if (counted) {
        c->counted++;
        c->last_us = now;
    }
    if (c == &s_rain) {
        if (counted) s_rain_flash_until = now + 300000;
        uint32_t i = s_rain_log_head % RAIN_LOG;
        s_rain_log[i].gap_ms = s_rain_prev_edge_us ? (uint32_t)((now - s_rain_prev_edge_us) / 1000) : 0;
        s_rain_log[i].counted = counted;
        s_rain_log_head++;
        s_rain_prev_edge_us = now;
    }
}

// ---------------------------------------------------------------- outputs
static int s_vane_pwr = 0;      // GPIO1: 1 = vane divider + moisture powered
static int s_mux_on = 0;        // GPIO21 is active low: 1 here = line low = UV/LDR powered
static int s_mux_ch = 0;        // SEL1:SEL0
static int s_charge = 1;        // GPIO7: 1 = FET on = charging (the pull-up's default)

static void apply_outputs(void)
{
    gpio_set_level(PIN_VANE_PWR, s_vane_pwr);
    gpio_set_level(PIN_MUX_EN, s_mux_on ? 0 : 1);
    gpio_set_level(PIN_MUX_SEL0, s_mux_ch & 1);
    gpio_set_level(PIN_MUX_SEL1, (s_mux_ch >> 1) & 1);
    gpio_set_level(PIN_CHARGE_EN, s_charge);
}

static void gpio_setup(void)
{
    // Outputs: set the level first so no pin glitches to the wrong state.
    apply_outputs();
    gpio_config_t out = {
        .pin_bit_mask = BIT64(PIN_VANE_PWR) | BIT64(PIN_MUX_EN) | BIT64(PIN_MUX_SEL0) |
                        BIT64(PIN_MUX_SEL1) | BIT64(PIN_CHARGE_EN),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&out));
    apply_outputs();

    // Inputs: the protoboard has the pull resistors (1M up on wind, 1M down on
    // rain and moisture), so the internal ones stay off to read the real wiring.
    gpio_config_t in = {
        .pin_bit_mask = BIT64(PIN_MOISTURE),
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&in));
    in.pin_bit_mask = BIT64(PIN_WIND_PULSE);
    in.intr_type = GPIO_INTR_NEGEDGE;           // anemometer pulls low
    ESP_ERROR_CHECK(gpio_config(&in));
    in.pin_bit_mask = BIT64(PIN_RAIN_PULSE);
    in.intr_type = GPIO_INTR_POSEDGE;           // rain switch closes to 3V3
    ESP_ERROR_CHECK(gpio_config(&in));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_WIND_PULSE, edge_isr, &s_wind));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_RAIN_PULSE, edge_isr, &s_rain));
}

// ---------------------------------------------------------------- ADC
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali[3];
static const adc_channel_t ADC_CHS[3] = { ADC_CH_WIND_DIR, ADC_CH_MUX, ADC_CH_BATTERY };
enum { A_VANE, A_MUX, A_BAT };

static void adc_setup(void)
{
    adc_oneshot_unit_init_cfg_t u = { .unit_id = ADC_UNIT_1 };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&u, &s_adc));
    adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    for (int i = 0; i < 3; i++) {
        ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc, ADC_CHS[i], &c));
        adc_cali_curve_fitting_config_t cc = {
            .unit_id = ADC_UNIT_1, .chan = ADC_CHS[i], .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali[i]) != ESP_OK) {
            s_cali[i] = NULL;
            ESP_LOGW(TAG, "no ADC calibration for channel %d: printing raw counts", ADC_CHS[i]);
        }
    }
}

// Average of 8 reads, in mV (or raw counts if calibration is missing).
static int adc_mv(int i)
{
    int sum = 0;
    for (int n = 0; n < 8; n++) {
        int raw = 0, mv = 0;
        adc_oneshot_read(s_adc, ADC_CHS[i], &raw);
        if (s_cali[i] && adc_cali_raw_to_voltage(s_cali[i], raw, &mv) == ESP_OK) sum += mv;
        else sum += raw;
    }
    return sum / 8;
}

// ---------------------------------------------------------------- BME280 (bme280.c)
static i2c_master_bus_handle_t s_bus;

static void i2c_setup(void)
{
    gpio_config_t probe = { .pin_bit_mask = BIT64(PIN_I2C_SDA) | BIT64(PIN_I2C_SCL), .mode = GPIO_MODE_INPUT };
    gpio_config(&probe);
    ESP_LOGI(TAG, "I2C lines before the driver (no internal pull-ups): SDA=%d SCL=%d (both 1 = BME280 pull-ups present)",
             gpio_get_level(PIN_I2C_SDA), gpio_get_level(PIN_I2C_SCL));
    i2c_master_bus_config_t b = {
        .i2c_port = -1, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,   // the Adafruit board has its own 10K pull-ups too
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&b, &s_bus));
    bme280_init(s_bus);
}

static void i2c_scan(void)
{
    // A timeout (not a NACK) means a line is held low: SDA/SCL shorted to GND,
    // swapped, or the BME280 board unpowered (its pull-ups go to its own VIN).
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    out("I2C scan on SDA=GPIO%d SCL=GPIO%d (levels now SDA=%d SCL=%d):", PIN_I2C_SDA, PIN_I2C_SCL,
           gpio_get_level(PIN_I2C_SDA), gpio_get_level(PIN_I2C_SCL));
    int found = 0;
    for (int a = 0x08; a < 0x78; a++) {
        esp_err_t e = i2c_master_probe(s_bus, a, 20);
        if (e == ESP_OK) { out(" 0x%02X", a); found++; }
        else if (e == ESP_ERR_TIMEOUT) {
            out(" bus stuck (timeout at 0x%02X): a line is held low. Check the BME280's VIN/GND, "
                   "and SDA/SCL for a short to GND or a swap.\n", a);
            esp_log_level_set("i2c.master", ESP_LOG_WARN);
            return;
        }
    }
    esp_log_level_set("i2c.master", ESP_LOG_WARN);
    out(found ? "\n" : " nothing answers (check SDA/SCL, 3V3 and GND to the BME280)\n");
    if (!bme280_present()) bme280_init(s_bus);
}

// ---------------------------------------------------------------- console
static void console_setup(void)
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&c));
    usb_serial_jtag_vfs_use_driver();
#else
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    uart_vfs_dev_use_driver(UART_NUM_0);
#endif
}

static int console_getc(void)
{
    uint8_t ch;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    return usb_serial_jtag_read_bytes(&ch, 1, 0) == 1 ? ch : -1;
#else
    return uart_read_bytes(UART_NUM_0, &ch, 1, 0) == 1 ? ch : -1;
#endif
}

static bool usb_host_present(void)
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    // The host's start-of-frame packets take a moment to show up after boot.
    for (int i = 0; i < 20; i++) {
        if (usb_serial_jtag_is_connected()) return true;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
#else
    return true;    // DevKitC: UART bridge, always treat as attended
#endif
}

static void help(void)
{
    out("\nKeys:  v vane+moisture power   e mux enable   0-3 mux channel   c charge switch\n"
           "       s I2C scan   r reset counts   p pause/resume printing   t auto charge toggle (10 s)\n"
           "       h this help\n"
           "Mux channel = SEL1:SEL0 (GPIO%d:GPIO%d). Moisture check: wet the sensor with vpwr=0 --\n"
           "moist=1 then means it has always-on power, not GPIO1.\n\n",
           PIN_MUX_SEL1, PIN_MUX_SEL0);
}

static void status_line(void)
{
    char bme[48] = "BME280 --";
    int32_t t, h; uint32_t p;
    if (bme280_read(&t, &p, &h)) {
        snprintf(bme, sizeof bme, "%" PRId32 ".%02d C %" PRIu32 ".%02" PRIu32 " hPa %" PRId32 ".%d %%RH",
                 t / 100, (int)((t < 0 ? -t : t) % 100), p / 100, p % 100, h / 1000, (int)((h < 0 ? -h : h) % 1000) / 100);
    }
    out("vpwr=%d mux=%s ch%d chg=%s | wind %" PRIu32 " (raw %" PRIu32 ") in=%d | rain %" PRIu32
           " (raw %" PRIu32 ") in=%d | moist=%d | vane %4d mV | mux %4d mV | bat %4d mV | %s\n",
           s_vane_pwr, s_mux_on ? "on " : "off", s_mux_ch, s_charge ? "on " : "off",
           s_wind.counted, s_wind.raw, gpio_get_level(PIN_WIND_PULSE),
           s_rain.counted, s_rain.raw, gpio_get_level(PIN_RAIN_PULSE),
           gpio_get_level(PIN_MOISTURE), adc_mv(A_VANE), adc_mv(A_MUX),
#if HAS_BATTERY_SENSE
           adc_mv(A_BAT) * 2,       // onboard 1M/1M divider, uncalibrated
#else
           0,
#endif
           bme);
}

void bench_test_run(void)
{
    console_setup();
    gpio_setup();
    adc_setup();
    i2c_setup();

    bool autocharge = !usb_host_present();
    ESP_LOGI(TAG, "Wiring bench test on %s%s", BOARD_NAME,
             autocharge ? ": no USB host, running the charge switch toggle" : "");
    help();

    bool paused = false;
    int64_t next_line = 0, next_toggle = esp_timer_get_time() + 10000000;
    for (;;) {
        int ch;
        while ((ch = console_getc()) >= 0) {
            switch (ch) {
            case 'v': s_vane_pwr ^= 1; break;
            case 'e': s_mux_on ^= 1; break;
            case '0': case '1': case '2': case '3': s_mux_ch = ch - '0'; break;
            case 'c': s_charge ^= 1; autocharge = false; break;
            case 't': autocharge = !autocharge; next_toggle = esp_timer_get_time() + 10000000; break;
            case 's': i2c_scan(); break;
            case 'r': s_wind.raw = s_wind.counted = s_rain.raw = s_rain.counted = 0; break;
            case 'p': paused = !paused; break;
            case 'h': case '?': help(); break;
            default: continue;
            }
            apply_outputs();
            next_line = 0;              // show the effect right away
        }

        int64_t now = esp_timer_get_time();
        if (autocharge && now >= next_toggle) {
            s_charge ^= 1;
            apply_outputs();
            next_toggle = now + 10000000;
            out("charge switch %s\n", s_charge ? "ON (charging)" : "OFF (cut)");
        }
        // LED: in charge-toggle mode it shows the switch; otherwise a short
        // heartbeat every 2 s. Either way a rain tip lights it for 300 ms.
        bool led = autocharge ? s_charge : (now / 1000) % 2000 < 50;
        status_led_set(led || now < s_rain_flash_until);

        static uint32_t rain_log_shown;
        while (rain_log_shown != s_rain_log_head) {
            if (s_rain_log_head - rain_log_shown > RAIN_LOG) rain_log_shown = s_rain_log_head - RAIN_LOG;
            uint32_t i = rain_log_shown++ % RAIN_LOG;
            out("rain edge: %s, %" PRIu32 " ms after the previous edge\n",
                s_rain_log[i].counted ? "COUNTED" : "ignored (lockout)", s_rain_log[i].gap_ms);
        }

        if (!paused && now >= next_line) {
            status_line();
            next_line = now + 1000000;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
