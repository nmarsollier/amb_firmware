/* i2c_bus — i2c_bus.c — I2C master bus factory.
 *
 * Creates an I2C master bus for a sensor. The SHT31 and the ADXL345 are wired
 * to different pins, so each driver creates its own bus during init.
 */
#include "i2c_bus.h"

#include "esp_log.h"

static const char *TAG = "I2C_BUS";

#define I2C_CLK_HZ  100000    /* 100 kHz standard mode */

/* One flag per bus port, remembering whether that port's creation failure has
 * already been logged.  Each port is owned by a single sensor module (SHT31 on
 * port 0, ADXL345 on port 1), so each element is read/written only by that
 * module's task — no shared read-modify-write and no cross-task synchronization. */
static bool s_bus_failed[I2C_NUM_MAX];

esp_err_t i2c_bus_create(i2c_port_t port, gpio_num_t sda, gpio_num_t scl,
                         i2c_master_bus_handle_t *out_bus) {
    if (out_bus == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Only a real bus port carries diagnostic state; I2C_NUM_MAX (or an invalid
     * value) must not index the array. */
    bool track = (unsigned) port < I2C_NUM_MAX;

    i2c_master_bus_config_t bus_config = {
        .i2c_port               = port,
        .sda_io_num             = sda,
        .scl_io_num             = scl,
        .clk_source             = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt      = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&bus_config, out_bus);
    if (err != ESP_OK) {
        if (track && !s_bus_failed[port]) {
            ESP_LOGE(TAG, "I2C bus init failed (port %d): %s", (int) port, esp_err_to_name(err));
            s_bus_failed[port] = true;
        }
        *out_bus = NULL;
        return err;
    }

    if (track) {
        s_bus_failed[port] = false;
    }

    ESP_LOGI(TAG, "I2C master bus ready (port %d, SDA %d, SCL %d, %d kHz)",
             (int) port, (int) sda, (int) scl, I2C_CLK_HZ / 1000);
    return ESP_OK;
}
