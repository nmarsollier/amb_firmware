#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/*
 * ADXL345 accelerometer on its own I2C bus (SDA = GPIO 12, SCL = GPIO 13).
 *
 * One sensor, with SDO tied to GND (address 0x53). Provides acceleration in g;
 * the vibration module turns it into movement figures.
 */

/* One physical reading, already converted to g. */
typedef struct {
    float x_g;
    float y_g;
    float z_g;
} AccelSample;

/*
 * Bring up the I2C bus, probe the sensor and configure it if present.
 * Returns ESP_OK when the sensor is present, or an error otherwise.
 */
esp_err_t accelerometer_init(void);

/* Reset the dedicated bus and restore sensor configuration. Call only from
 * the sampling task, with no concurrent reads. Also retries an absent sensor. */
esp_err_t accelerometer_recover(void);

/*
 * Read `n_samples` samples from the FIFO and convert them to g.
 * Returns ESP_OK on success.
 */
esp_err_t accelerometer_read_fifo(AccelSample *samples, size_t n_samples);

/* Number of samples currently available in the FIFO (0-32). */
esp_err_t accelerometer_fifo_entries(uint8_t *out);

/* Report the Overrun flag (INT_SOURCE bit 0).  It is set when new data replaces
 * unread data (in stream mode, when the FIFO fills) and is cleared by reading
 * the DATA registers, so it MUST be read before consuming the FIFO.  Returns
 * ESP_OK and sets *overrun, or an error when the register read fails (continuity
 * is then unknown). */
esp_err_t accelerometer_fifo_overrun(bool *overrun);
