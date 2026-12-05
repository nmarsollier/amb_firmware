/* Runtime - runtime_setup.c
 *
 * Purpose: initialize the subsystems needed before the runtime loop starts.
 */
#include "runtime.h"

#include "esp_err.h"
#include "esp_log.h"

#include "environment.h"
#include "led.h"
#include "usb_cdc.h"
#include "vibration.h"

static const char *TAG = "RUNTIME_SETUP";

/*
 * Business use case: prepare the temperature/vibration module for operation.
 *
 * Objective: bring the core services, the environment and vibration sensors and
 * the USB transport online so the module starts in a usable state.
 */
void setup_init(void) {
    led_init();

    /* ADXL345 first, before the SHT31: the SHT31's clock stretching can
     * leave SCL held and corrupt the ADXL345's configuration. */
    vibration_init();
    environment_init();

    /* USB CDC-ACM transport — the protocol is wired to it by proto_init(). */
    esp_err_t cdc_result = usb_cdc_init();
    if (cdc_result != ESP_OK) {
        ESP_LOGW(TAG, "USB CDC init failed: %s", esp_err_to_name(cdc_result));
    }

    ESP_LOGI(TAG, "Board ready");
}
