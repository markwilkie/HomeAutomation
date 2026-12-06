// BME280 on I2C (Adafruit board, SDO floating high -> address 0x77, PLAN.md M2).
// Forced mode, x1 oversampling; Bosch integer compensation (datasheet 4.2.3).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

#define BME280_ADDR 0x77

// Probe and read calibration. Safe to call again after a failure.
bool bme280_init(i2c_master_bus_handle_t bus);

// One forced measurement. t in 0.01 C, p in Pa, h in 0.001 %RH.
// Returns false (and needs bme280_init again) if the sensor didn't answer.
bool bme280_read(int32_t *t, uint32_t *p, uint32_t *h);

bool bme280_present(void);
