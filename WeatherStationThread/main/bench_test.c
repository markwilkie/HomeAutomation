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

// ---------------------------------------------------------------- BME280
// Adafruit board, SDO floating high -> 0x77 (PLAN.md M2). Forced mode, x1
// oversampling; integer compensation from the Bosch BME280 datasheet 4.2.3.
#define BME_ADDR 0x77
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_bme;
static bool s_bme_ok;
static struct {
    uint16_t T1; int16_t T2, T3;
    uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3; int16_t H2, H4, H5; int8_t H6;
} cal;

static esp_err_t bme_rd(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_bme, &reg, 1, buf, n, 50);
}

static esp_err_t bme_wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_bme, b, 2, 50);
}

static void bme_init(void)
{
    s_bme_ok = false;
    if (!s_bme) {
        i2c_device_config_t d = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BME_ADDR,
                                  .scl_speed_hz = 100000 };
        if (i2c_master_bus_add_device(s_bus, &d, &s_bme) != ESP_OK) return;
    }
    uint8_t id = 0, a[26], h[7];
    if (bme_rd(0xD0, &id, 1) != ESP_OK) { ESP_LOGW(TAG, "BME280: no answer at 0x%02X", BME_ADDR); return; }
    if (id != 0x60) { ESP_LOGW(TAG, "BME280: chip id 0x%02X, expected 0x60", id); return; }
    if (bme_rd(0x88, a, 26) != ESP_OK || bme_rd(0xE1, h, 7) != ESP_OK) return;
#define U16(p) ((uint16_t)((p)[0] | ((p)[1] << 8)))
    cal.T1 = U16(a + 0); cal.T2 = U16(a + 2); cal.T3 = U16(a + 4);
    cal.P1 = U16(a + 6); cal.P2 = U16(a + 8); cal.P3 = U16(a + 10); cal.P4 = U16(a + 12);
    cal.P5 = U16(a + 14); cal.P6 = U16(a + 16); cal.P7 = U16(a + 18); cal.P8 = U16(a + 20);
    cal.P9 = U16(a + 22); cal.H1 = a[25];
    cal.H2 = U16(h + 0); cal.H3 = h[2];
    cal.H4 = (int16_t)((int8_t)h[3] * 16 | (h[4] & 0x0F));
    cal.H5 = (int16_t)((int8_t)h[5] * 16 | (h[4] >> 4));
    cal.H6 = (int8_t)h[6];
#undef U16
    s_bme_ok = true;
    ESP_LOGI(TAG, "BME280 found at 0x%02X (chip id 0x60)", BME_ADDR);
}

// Returns false if the sensor didn't answer. t in 0.01 C, p in Pa, h in 0.001 %RH.
static bool bme_read(int32_t *t, uint32_t *p, uint32_t *h)
{
    if (!s_bme_ok) return false;
    if (bme_wr(0xF2, 0x01) != ESP_OK || bme_wr(0xF4, 0x25) != ESP_OK) { s_bme_ok = false; return false; }
    uint8_t st = 0x08;
    for (int i = 0; i < 20 && (st & 0x08); i++) {
        vTaskDelay(pdMS_TO_TICKS(2));
        if (bme_rd(0xF3, &st, 1) != ESP_OK) { s_bme_ok = false; return false; }
    }
    uint8_t d[8];
    if (bme_rd(0xF7, d, 8) != ESP_OK) { s_bme_ok = false; return false; }
    int32_t adc_P = (d[0] << 12) | (d[1] << 4) | (d[2] >> 4);
    int32_t adc_T = (d[3] << 12) | (d[4] << 4) | (d[5] >> 4);
    int32_t adc_H = (d[6] << 8) | d[7];

    int32_t v1 = ((((adc_T >> 3) - ((int32_t)cal.T1 << 1))) * cal.T2) >> 11;
    int32_t v2 = (((((adc_T >> 4) - (int32_t)cal.T1) * ((adc_T >> 4) - (int32_t)cal.T1)) >> 12) * cal.T3) >> 14;
    int32_t t_fine = v1 + v2;
    *t = (t_fine * 5 + 128) >> 8;

    int64_t q1 = (int64_t)t_fine - 128000;
    int64_t q2 = q1 * q1 * cal.P6;
    q2 += (q1 * cal.P5) << 17;
    q2 += (int64_t)cal.P4 << 35;
    q1 = ((q1 * q1 * cal.P3) >> 8) + ((q1 * cal.P2) << 12);
    q1 = ((((int64_t)1) << 47) + q1) * cal.P1 >> 33;
    if (q1 == 0) {
        *p = 0;
    } else {
        int64_t pp = 1048576 - adc_P;
        pp = (((pp << 31) - q2) * 3125) / q1;
        q1 = ((int64_t)cal.P9 * (pp >> 13) * (pp >> 13)) >> 25;
        q2 = ((int64_t)cal.P8 * pp) >> 19;
        pp = ((pp + q1 + q2) >> 8) + ((int64_t)cal.P7 << 4);
        *p = (uint32_t)(pp / 256);
    }

    int32_t x = t_fine - 76800;
    x = (((((adc_H << 14) - ((int32_t)cal.H4 << 20) - ((int32_t)cal.H5 * x)) + 16384) >> 15) *
         (((((((x * (int32_t)cal.H6) >> 10) * (((x * (int32_t)cal.H3) >> 11) + 32768)) >> 10) + 2097152) *
           (int32_t)cal.H2 + 8192) >> 14));
    x = x - (((((x >> 15) * (x >> 15)) >> 7) * (int32_t)cal.H1) >> 4);
    x = x < 0 ? 0 : (x > 419430400 ? 419430400 : x);
    *h = (uint32_t)(((uint64_t)(x >> 12) * 1000) / 1024);
    return true;
}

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
    bme_init();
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
    if (!s_bme_ok) bme_init();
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
    int32_t t; uint32_t p, h;
    if (bme_read(&t, &p, &h)) {
        snprintf(bme, sizeof bme, "%" PRId32 ".%02d C %" PRIu32 ".%02" PRIu32 " hPa %" PRIu32 ".%" PRIu32 " %%RH",
                 t / 100, (int)((t < 0 ? -t : t) % 100), p / 100, p % 100, h / 1000, (h % 1000) / 100);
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
