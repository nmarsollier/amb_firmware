#pragma once

#include <stdbool.h>

/*
 * Environment sensors — ambient temperature/humidity from the SHT31 (I2C). The
 * dew point is computed from the ambient temperature and humidity.
 *
 * Measurements are refreshed by environment_update() from the runtime loop and
 * cached; the getters return the last cached values.  environment_get_reading()
 * returns a coherent snapshot (all fields from the same measurement) so a
 * response never mixes a new temperature with a stale humidity.
 */

/* One coherent ambient measurement.  `valid` means the last read succeeded;
 * `present` means the sensor answered its last probe (at boot or during
 * recovery).  Both are guarded by the environment mutex. */
typedef struct {
    float ambient_c;
    float humidity_pct;
    float dew_point_c;
    bool valid;
    bool present;
} EnvironmentReading;

void environment_init(void);

/* Refresh the SHT31 read into the cache. */
void environment_update(void);

/* True when the last SHT31 read succeeded (ambient/humidity/dew are valid). */
bool environment_ambient_valid(void);

/* Coherent snapshot of the last measurement, taken atomically. */
EnvironmentReading environment_get_reading(void);
