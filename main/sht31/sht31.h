#pragma once

#include <stdbool.h>

#include "esp_err.h"

/*
 * SHT31-D temperature/humidity sensor on its own I2C bus
 * (SDA = GPIO 8, SCL = GPIO 9).
 *
 * One sensor, ADDR tied to GND (address 0x44). Provides ambient temperature and
 * relative humidity; the environment module turns them into the reported
 * figures and computes the dew point.
 */

/*
 * Attach the sensor to its I2C bus, probe it and prime it if present.
 * Returns ESP_OK when the sensor is present, or an error otherwise.
 */
esp_err_t sht31_init(void);

/* True when the sensor last answered a probe (at boot or during autonomous
 * recovery); it can change during operation. */
bool sht31_is_present(void);

/*
 * Re-probe the sensor on the existing bus/device handles (or re-initialise from
 * scratch when they were never created).  Returns ESP_OK when the sensor is
 * present, or an error otherwise.  Mirrors accelerometer_recover().
 */
esp_err_t sht31_recover(void);

/*
 * Run one single-shot measurement and fill `temp_c` / `humidity_pct`.
 * Returns ESP_OK on success, or an error on an I2C or CRC failure.
 */
esp_err_t sht31_read(float *temp_c, float *humidity_pct);
