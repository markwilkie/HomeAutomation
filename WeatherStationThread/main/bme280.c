// BME280 driver, see bme280.h. Checked on the FireBeetle bench 2026-12-05.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "bme280.h"

static const char *TAG = "bme280";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static int32_t s_raw_h;
static struct {
    uint16_t T1; int16_t T2, T3;
    uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3; int16_t H2, H4, H5; int8_t H6;
} cal;

static esp_err_t rd(uint8_t reg, uint8_t *buf, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, 50);
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_dev, b, 2, 50);
}

bool bme280_present(void) { return s_ok; }

int32_t bme280_raw_humidity(void) { return s_raw_h; }

bool bme280_init(i2c_master_bus_handle_t bus)
{
    s_ok = false;
    s_bus = bus;
    if (!s_dev) {
        i2c_device_config_t d = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BME280_ADDR,
                                  .scl_speed_hz = 100000 };
        if (i2c_master_bus_add_device(s_bus, &d, &s_dev) != ESP_OK) return false;
    }
    uint8_t id = 0, a[26], h[7];
    if (rd(0xD0, &id, 1) != ESP_OK) { ESP_LOGW(TAG, "no answer at 0x%02X", BME280_ADDR); return false; }
    if (id != 0x60) { ESP_LOGW(TAG, "chip id 0x%02X, expected 0x60", id); return false; }
    if (rd(0x88, a, 26) != ESP_OK || rd(0xE1, h, 7) != ESP_OK) return false;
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
    s_ok = true;
    ESP_LOGI(TAG, "found at 0x%02X", BME280_ADDR);
    return true;
}

bool bme280_read(int32_t *t, uint32_t *p, int32_t *h)
{
    if (!s_ok) return false;
    if (wr(0xF2, 0x01) != ESP_OK || wr(0xF4, 0x25) != ESP_OK) { s_ok = false; return false; }
    uint8_t st = 0x08;
    for (int i = 0; i < 20 && (st & 0x08); i++) {
        vTaskDelay(pdMS_TO_TICKS(2));
        if (rd(0xF3, &st, 1) != ESP_OK) { s_ok = false; return false; }
    }
    uint8_t d[8];
    if (rd(0xF7, d, 8) != ESP_OK) { s_ok = false; return false; }
    int32_t adc_P = (d[0] << 12) | (d[1] << 4) | (d[2] >> 4);
    int32_t adc_T = (d[3] << 12) | (d[4] << 4) | (d[5] >> 4);
    int32_t adc_H = (d[6] << 8) | d[7];
    s_raw_h = adc_H;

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
    // Not capped (0.9.4, issue #54): the datasheet clamps to 0..100 %RH,
    // which hid how far over 100 this sensor reads. x is Q22.10 %RH << 12.
    *h = (int32_t)(((int64_t)(x >> 12) * 1000) / 1024);
    return true;
}
