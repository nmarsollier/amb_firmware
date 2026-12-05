/* Sht31 — sht31_init.c
 *
 * Purpose: bring up the SHT31 sensor on its own I2C bus and recover it
 * autonomously when it is absent at boot or fails during operation.
 *
 * The bus and device handles are created once and kept in the sensor state, so
 * a later sht31_recover() reuses them instead of creating duplicates.  A
 * missing sensor is not fatal: the environment module reports ambient/humidity
 * unavailable until a successful read, and keeps retrying at a bounded rate.
 */
#include "sht31_internal.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "i2c_bus.h"

static const char *TAG = "SHT31_INIT";

Sht31Sensor sht31_sensor;

/* Logs the device-attach failure once, so a persistent failure during
 * autonomous recovery does not repeat the same diagnostic on every retry. */
static bool s_device_logged;

/* Set once the current "absent" state has been reported (boot probe failure, or
 * a recovery reset/probe failure), so the specific recovery reason is logged
 * once per transition rather than on every retry.  Cleared on recovery. */
static bool s_absent_logged;

bool sht31_is_present(void) {
    return sht31_sensor.present;
}

/* Probe the sensor (3 attempts) on the existing bus.  Returns ESP_OK once it
 * ACKs, or the last probe error.  The retries are silent: the caller reports a
 * single consolidated failure (once) rather than one line per attempt, so a
 * persistent absence during autonomous recovery never repeats the same message. */
static esp_err_t probe_with_retry(i2c_master_bus_handle_t bus) {
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        err = i2c_master_probe(bus, sht31_sensor.address, SHT31_TIMEOUT_MS);
        if (err == ESP_OK) {
            break;
        }
    }
    return err;
}

/* The first single-shot after power-up or a bus reset can be stale; run one and
 * discard it so the next read is fresh. */
static void prime_sensor(void) {
    float t, h;
    sht31_read(&t, &h);
}

esp_err_t sht31_init(void) {
    sht31_sensor.address = SHT31_ADDR;
    sht31_sensor.present = false;

    if (sht31_sensor.bus_handle == NULL) {
        esp_err_t err = i2c_bus_create(SHT31_I2C_PORT, SHT31_I2C_SDA_GPIO,
                                       SHT31_I2C_SCL_GPIO, &sht31_sensor.bus_handle);
        if (err != ESP_OK) {
            return err;
        }
    }

    if (sht31_sensor.dev_handle == NULL) {
        i2c_device_config_t dev_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address  = sht31_sensor.address,
            .scl_speed_hz    = SHT31_CLK_HZ,
        };
        esp_err_t err = i2c_master_bus_add_device(sht31_sensor.bus_handle, &dev_config,
                                                  &sht31_sensor.dev_handle);
        if (err != ESP_OK) {
            /* Keep the bus handle: a later sht31_recover() reuses it and retries
             * the device attachment, mirroring accelerometer_init(). */
            if (!s_device_logged) {
                ESP_LOGE(TAG, "addr 0x%02X: device handle failed: %s",
                         sht31_sensor.address, esp_err_to_name(err));
                s_device_logged = true;
            }
            return err;
        }
        s_device_logged = false;
    }

    esp_err_t err = probe_with_retry(sht31_sensor.bus_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "addr 0x%02X: not present after 3 attempts (%s) — will keep retrying",
                 sht31_sensor.address, esp_err_to_name(err));
        s_absent_logged = true;   /* the absence is already reported */
        return err;   /* keep bus + device handles for sht31_recover() */
    }

    prime_sensor();
    sht31_sensor.present = true;
    ESP_LOGI(TAG, "SHT31 at 0x%02X ready", sht31_sensor.address);
    return ESP_OK;
}

esp_err_t sht31_recover(void) {
    if (sht31_sensor.bus_handle == NULL || sht31_sensor.dev_handle == NULL) {
        return sht31_init();
    }

    sht31_sensor.present = false;

    /* Reset the bus (the SHT31's clock stretching can leave SCL held) and
     * re-probe; the SHT31 needs no register configuration beyond a successful
     * probe.  Each failure reason is reported once per transition. */
    esp_err_t err = i2c_master_bus_reset(sht31_sensor.bus_handle);
    if (err != ESP_OK) {
        if (!s_absent_logged) {
            ESP_LOGW(TAG, "addr 0x%02X: bus reset failed (%s)",
                     sht31_sensor.address, esp_err_to_name(err));
            s_absent_logged = true;
        }
        return err;
    }

    err = i2c_master_probe(sht31_sensor.bus_handle, sht31_sensor.address,
                           SHT31_TIMEOUT_MS);
    if (err != ESP_OK) {
        if (!s_absent_logged) {
            ESP_LOGW(TAG, "addr 0x%02X: probe failed (%s)",
                     sht31_sensor.address, esp_err_to_name(err));
            s_absent_logged = true;
        }
        return err;
    }

    prime_sensor();
    sht31_sensor.present = true;
    s_absent_logged = false;
    return ESP_OK;
}
