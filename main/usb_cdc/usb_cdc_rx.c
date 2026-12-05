/* USB CDC — usb_cdc_rx.c — RX task + receive callback registration. */
#include "usb_cdc.h"
#include "usb_cdc_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "sdkconfig.h"

#include "tinyusb_cdc_acm.h"
#include "class/cdc/cdc_device.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "USB_CDC_RX";

/* The RX task stack runs the whole frame path (drain buffer → proto_dispatch →
 * handler), which nests several ~2 KiB buffers on the stack (dispatch body,
 * response out, params). Keep it well above that so a stack overflow cannot
 * corrupt the FreeRTOS scheduler state. */
#define USB_CDC_RX_TASK_STACK_BYTES 16384
#define USB_CDC_RX_TASK_PRIORITY    19   /* below TinyUSB (20), above dispatch work */
#define USB_CDC_RX_TASK_CORE        0

SemaphoreHandle_t usb_cdc_rx_sem;
SemaphoreHandle_t usb_cdc_tx_mutex;

static usb_cdc_rx_fn s_rx_fn;
static void *s_rx_arg;

/* Single RX task — safe to keep this drain buffer off the stack. */
static uint8_t s_rx_buf[CONFIG_TINYUSB_CDC_RX_BUFSIZE];

/* Deferred RX FIFO flush (DTR deassert).  The TinyUSB line-state callback sets
 * this; the RX task applies it before draining, so stale bytes from a terminated
 * session cannot complete or initiate commands in the new session (AMB43). */
static atomic_bool s_rx_reset_pending;

void usb_cdc_set_rx_callback(usb_cdc_rx_fn cb, void *arg) {
    s_rx_fn = cb;
    s_rx_arg = arg;
}

static usb_cdc_service_fn s_service_fn;
static void *s_service_arg;

void usb_cdc_set_service_callback(usb_cdc_service_fn cb, void *arg) {
    s_service_fn = cb;
    s_service_arg = arg;
}

/* Invoke the protocol's pre-drain service (deferred session resets) once, before
 * any bytes are acquired, so the session state is coherent with the acquisition. */
static void usb_cdc_service(void) {
    if (s_service_fn != NULL) {
        s_service_fn(s_service_arg);
    }
}

void usb_cdc_rx_reset(void) {
    atomic_store(&s_rx_reset_pending, true);
    if (usb_cdc_rx_sem != NULL) {
        xSemaphoreGive(usb_cdc_rx_sem);
    }
}

void usb_cdc_rx_service(void) {
    if (atomic_exchange(&s_rx_reset_pending, false)) {
        tud_cdc_n_read_flush(TINYUSB_CDC_ACM_0);
    }
}

/* Drain the CDC RX FIFO until empty and forward every chunk to the registered
 * callback.  The protocol/TX/RX services run before each read, so a teardown
 * between chunks is observed and each chunk is acquired under the current
 * session epoch (a reconnect cannot read new bytes under the previous epoch). */
static void usb_cdc_drain(void) {
    size_t received = 0;

    while (true) {
        usb_cdc_tx_service();
        usb_cdc_rx_service();
        usb_cdc_service();

        if (tinyusb_cdcacm_read(TINYUSB_CDC_ACM_0, s_rx_buf, sizeof(s_rx_buf), &received) != ESP_OK
            || received == 0) {
            break;
        }
        if (s_rx_fn != NULL) {
            s_rx_fn(s_rx_buf, received, s_rx_arg);
        }
    }
}

static void usb_cdc_rx_task(void *arg) {
    (void) arg;

    while (true) {
        if (xSemaphoreTake(usb_cdc_rx_sem, portMAX_DELAY) == pdTRUE) {
            usb_cdc_drain();
        }
    }
}

esp_err_t usb_cdc_rx_task_start(void) {
    if (xTaskCreatePinnedToCore(usb_cdc_rx_task, "usb_cdc_rx",
                                USB_CDC_RX_TASK_STACK_BYTES, NULL,
                                USB_CDC_RX_TASK_PRIORITY, NULL,
                                USB_CDC_RX_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "failed to create RX task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
