// BME280 on I2C (Adafruit board, SDO floating high -> address 0x77, PLAN.md M2).
// Forced mode, x1 oversampling; Bosch integer compensation (datasheet 4.2.3).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

#define BME280_ADDR 0x77

// Probe and read calibration. Safe to call again after a failure.
bool bme280_init(i2c_master_bus_handle_t bus);

// One forced measurement. t in 0.01 C, p in Pa, h in 0.001 %RH. h is NOT
// clamped to 0..100 % (0.9.4): a drifted sensor can read over 100.
// Returns false (and needs bme280_init again) if the sensor didn't answer.
bool bme280_read(int32_t *t, uint32_t *p, int32_t *h);

// Humidity ADC count (16 bit) from the last successful read.
int32_t bme280_raw_humidity(void);

bool bme280_present(void);
