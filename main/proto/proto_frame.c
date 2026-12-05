/* Proto — proto_frame.c — CSV line framing over the CDC byte stream.
 *
 * The frame parser assembles LF-terminated lines incrementally (a USB read is
 * never a message boundary), drops CR immediately before LF, and delivers the
 * buffered prefix of a failed line so the dispatcher can still correlate by
 * cmd/id before discarding the rest.  A partial line idle past
 * PROTO_RX_STUCK_US is abandoned so its continuation is never read as a new
 * command.  No new tasks: this runs in the existing CDC RX callback.
 */
#include "proto_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "usb_cdc.h"

static const char *TAG = "PROTO_FRAME";

/* Drop a partial line that fails to complete within this window. */
#define PROTO_RX_STUCK_US 1000000

static proto_line_parser_t s_parser;
static int64_t s_progress_us;

/* Deferred DTR-initiated resets (AUD-01/AMB39).  The TinyUSB line-state callback
 * sets these; the RX task applies them in proto_service() before acquiring any
 * bytes, so the parser and session are never reset while a command is being
 * dispatched. */
static atomic_bool s_session_reset_pending;
static atomic_bool s_frame_reset_pending;

/* Session epoch, bumped on every teardown request (DTR deassert).  proto_service()
 * captures the epoch for the bytes about to be acquired; a line whose epoch no
 * longer matches (a teardown happened during acquisition or dispatch) is refused,
 * so a coalesced RX block cannot keep executing under a terminated session. */
static atomic_uint s_session_epoch;
static uint32_t s_acq_epoch;

void proto_request_session_reset(void) {
    atomic_fetch_add(&s_session_epoch, 1);
    atomic_store(&s_session_reset_pending, true);
}

void proto_request_frame_reset(void) {
    atomic_store(&s_frame_reset_pending, true);
}

/* Apply any pending deferred reset and associate subsequent RX bytes with the
 * resulting session (RX task only, before acquisition).  The epoch is captured
 * BEFORE the resets: a teardown that races this function is then observed as an
 * epoch mismatch by the lines that follow, rather than adopting the new epoch
 * while the reset is still pending. */
void proto_service(void) {
    uint32_t epoch = atomic_load(&s_session_epoch);
    if (atomic_exchange(&s_session_reset_pending, false)) {
        proto_session_reset();
    }
    if (atomic_exchange(&s_frame_reset_pending, false)) {
        proto_frame_reset();
    }
    s_acq_epoch = epoch;
}

/* Called by proto_line_feed for each complete or failed line. */
static void proto_on_line(const char *line, bool valid) {
    if (atomic_load(&s_session_epoch) != s_acq_epoch) {
        /* A teardown happened since acquisition: the line belongs to the
         * terminated session.  Refuse it without executing (already-executed side
         * effects are not rolled back; the response is not transmitted). */
        return;
    }
    if (valid) {
        proto_dispatch_line(line);
    } else {
        proto_dispatch_malformed(line);
    }
}

void proto_feed(const uint8_t *data, size_t len) {
    /* A partial line idle past the window is stuck.  Its buffered prefix is
     * delivered as malformed (for correlation / handshake revocation), then the
     * remainder is discarded up to the next LF, never interpreted as a new
     * command.  A pending CR alone also counts as a partial line. */
    if ((s_parser.len > 0 || s_parser.saw_cr)
        && (esp_timer_get_time() - s_progress_us) > PROTO_RX_STUCK_US) {
        proto_line_abandon(&s_parser, proto_on_line);
    }
    s_progress_us = esp_timer_get_time();

    proto_line_feed(&s_parser, data, len, proto_on_line);
}

/* Drop any half-received line.  Called on host reconnect so a line split across
 * the old and new sessions cannot be completed by the new bytes. */
void proto_frame_reset(void) {
    proto_line_reset(&s_parser);
}

void proto_send_line(const char *line) {
    if (line == NULL) {
        return;
    }
    proto_send_payload(line, strlen(line));
}

/* Send an explicit-length payload plus a single LF (AMB31).  The payload is not
 * NUL-terminated and must not be read past `len`. */
void proto_send_payload(const char *payload, size_t len) {
    if (payload == NULL || len == 0 || len > PROTO_MAX_LINE) {
        ESP_LOGW(TAG, "refusing to send %u-byte payload", (unsigned) len);
        return;
    }
    /* Do not transmit an old-session response into a new session: if the epoch
     * changed since acquisition, the command belongs to the terminated session. */
    if (atomic_load(&s_session_epoch) != s_acq_epoch) {
        return;
    }

    char buf[PROTO_MAX_LINE + 2];
    memcpy(buf, payload, len);
    buf[len] = '\n';
    if (!usb_cdc_send((const uint8_t *) buf, len + 1)) {
        ESP_LOGW(TAG, "failed to queue %u-byte line", (unsigned) (len + 1));
    }
}

/* Emit a cached response: the full payload when present, else the result-only
 * line.  LF is appended exactly once. */
void proto_send_recorded(uint32_t cmd, uint32_t id, uint8_t result,
                         const char *payload, uint16_t payload_len) {
    if (payload != NULL && payload_len > 0) {
        proto_send_payload(payload, payload_len);
    } else {
        proto_send_result(cmd, id, result);
    }
}

void proto_send_result(uint32_t cmd, uint32_t id, uint8_t result) {
    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%lu,%lu,%u",
                            (unsigned long) cmd, (unsigned long) id,
                            (unsigned) result);
    proto_send_writer(&w);
}

void proto_send_writer(proto_csv_writer_t *w) {
    if (w->overflow) {
        ESP_LOGW(TAG, "refusing to send an over-long response");
        return;
    }
    proto_send_line(w->buf);
}

/* Finalize a response writer: send its line, or answer INTERNAL when the line
 * was truncated (a serialization failure, §11).  Used by the read-only STATE
 * handlers. */
void proto_send_writer_checked(uint32_t cmd, uint32_t id, proto_csv_writer_t *w) {
    if (w->overflow) {
        proto_send_result(cmd, id, PROTO_RESULT_INTERNAL);
        return;
    }
    proto_send_line(w->buf);
}
