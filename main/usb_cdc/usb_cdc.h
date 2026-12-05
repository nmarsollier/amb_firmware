#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * USB CDC-ACM transport for the temperature/vibration protocol.
 *
 * Configures the ESP32-S3 USB OTG peripheral as a single CDC-ACM serial port
 * via TinyUSB.  The host sees a plain serial port; the temperature/vibration
 * protocol is carried as length-prefixed JSON frames over that byte stream.
 */

/* Callback invoked with every chunk of bytes received from the host.
 * Runs in the CDC RX task context, not in a TinyUSB callback. */
typedef void (*usb_cdc_rx_fn)(const uint8_t *data, size_t len, void *arg);

/*
 * Install the TinyUSB CDC-ACM device and start the RX task.
 * Returns ESP_OK on success; the device enumerates as a serial port once the
 * host re-enumerates.
 */
esp_err_t usb_cdc_init(void);

/* Release application USB and prepare the ROM download connection before reboot. */
esp_err_t usb_cdc_prepare_download(void);

/* Register the receive callback invoked by the RX task. */
void usb_cdc_set_rx_callback(usb_cdc_rx_fn cb, void *arg);

/* Callback invoked when the host asserts (connected) or deasserts
 * (disconnected) DTR — i.e. opens or closes the serial port. */
typedef void (*usb_cdc_conn_fn)(bool connected, void *arg);

/* Register a callback invoked on host connect/disconnect (DTR change). */
void usb_cdc_set_conn_callback(usb_cdc_conn_fn cb, void *arg);

/* Callback invoked by the RX task once, before each drain, so the protocol can
 * apply deferred session resets before acquiring new bytes. */
typedef void (*usb_cdc_service_fn)(void *arg);

/* Register the pre-drain service callback. */
void usb_cdc_set_service_callback(usb_cdc_service_fn cb, void *arg);

/*
 * Wait up to one second for space, then queue the complete frame and flush.
 * Returns false on disconnect or timeout without queueing a partial frame.
 * The caller may retry; ordinary backpressure does not disable future sends.
 */
bool usb_cdc_send(const uint8_t *data, size_t len);
