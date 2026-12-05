/* Proto — proto_init.c — wire the CDC receive stream to the CSV frame parser. */
#include "proto.h"
#include "proto_internal.h"

#include "usb_cdc.h"

static void proto_rx(const uint8_t *data, size_t len, void *arg) {
    (void) arg;
    proto_feed(data, len);
}

/* Pre-drain service: apply deferred resets and capture the session epoch for the
 * bytes the RX task is about to acquire. */
static void proto_service_cb(void *arg) {
    (void) arg;
    proto_service();
}

/* The TinyUSB line-state callback runs in the TinyUSB task, which can preempt
 * the RX task mid-dispatch.  It must not reset the parser or session directly:
 * it only requests a deferred reset, applied by the RX task at the start of the
 * next proto_feed (AUD-01/AMB39). */
static void proto_on_conn(bool connected, void *arg) {
    (void) arg;
    if (!connected) {
        /* The client closed the serial port: clear handshake authorization and
         * the idempotency cache (deferred). */
        proto_request_session_reset();
    } else {
        /* Host reconnected: drop any half-received line (deferred). */
        proto_request_frame_reset();
    }
}

void proto_init(void) {
    proto_session_init();
    usb_cdc_set_rx_callback(proto_rx, NULL);
    usb_cdc_set_conn_callback(proto_on_conn, NULL);
    usb_cdc_set_service_callback(proto_service_cb, NULL);
}
