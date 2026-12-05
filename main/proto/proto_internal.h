/* proto_internal.h — internal API shared among the PROTO01 CSV module files. */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto_csv.h"
#include "proto_line.h"

/* ── Device identity (reported by the handshake) ─────────────── */

/* Wire device_type value for accessories (§6.1). */
#define AMB_DEVICE_TYPE       1
/* device_id discriminates amb from eaf/fan (§4). */
#define AMB_DEVICE_ID         "amb"
/* Firmware build version reported by the handshake (§4, §15-I). */
#define AMB_FIRMWARE_VERSION  "0.1.0"

/* Response buffer: a full line plus the terminating NUL (LF is appended on
 * send, CR is never emitted). */
#define PROTO_RESPONSE_BUF_SIZE (PROTO_MAX_LINE + 1)

/* ── Session / identity (proto_session.c) ─────────────────────── */

void proto_session_init(void);
uint32_t proto_boot_id(void);
bool proto_session_handshake_done(void);
void proto_session_mark_handshake(void);
/* Revoke protocol authorization (a failed/incompatible handshake) without
 * touching the idempotency cache. */
void proto_session_invalidate(void);
/* Full session teardown: revoke authorization and clear the idempotency cache. */
void proto_session_reset(void);

/* ── Idempotency (proto_session.c) ────────────────────────────── */

typedef enum {
    PROTO_IDEM_MISS = 0,   /* not seen — execute */
    PROTO_IDEM_REPLAY,     /* seen with same cmd — replay recorded response */
    PROTO_IDEM_COLLISION,  /* seen with different cmd — reject */
} proto_idem_result_t;

/* Lookup a cached id.  On REPLAY, fills *result_out (always) and, when the
 * entry carries a full payload, *payload_out / *payload_len_out (else
 * NULL/0).  `cmd` is compared at full uint32 width. */
proto_idem_result_t proto_action_lookup(uint32_t id, uint32_t cmd,
                                        uint8_t *result_out,
                                        const char **payload_out,
                                        uint16_t *payload_len_out);

/* Record an executed command.  `payload` (when non-NULL) is the full serialized
 * response line WITHOUT LF/NUL of length `payload_len`; a NULL payload is a
 * result-only entry replayed as "<cmd>,<id>,<result>".  A cached entry is
 * immutable and never overwritten. */
void proto_action_record(uint32_t id, uint32_t cmd, uint8_t result,
                         const char *payload, uint16_t payload_len);

/* True when `id` is cached under a different command — a collision that must be
 * rejected regardless of which command carries it. */
bool proto_id_collides(uint32_t id, uint32_t cmd);

/* Idempotency gate for a recorded command: on REPLAY emits the recorded
 * response, on COLLISION emits INVALID_REQUEST, and returns false in both
 * cases (the caller must not execute).  Returns true on MISS. */
bool proto_action_admit(uint32_t cmd, uint32_t id);

/* ── Framing (proto_frame.c) ──────────────────────────────────── */

void proto_feed(const uint8_t *data, size_t len);
void proto_frame_reset(void);
void proto_send_line(const char *line);

/* Request a session teardown / frame reset from the TinyUSB DTR callback.  The
 * reset is deferred to the RX task (applied at the start of proto_feed), so the
 * callback never mutates parser or session state concurrently with dispatch
 * (AUD-01/AMB39). */
void proto_request_session_reset(void);   /* DTR deassert (disconnect) */
void proto_request_frame_reset(void);     /* DTR assert (connect) */

/* Apply pending deferred resets and capture the session epoch for the bytes
 * about to be acquired.  Called by the RX task (or a host test) before feeding
 * bytes; it is the single ownership boundary for the session lifecycle. */
void proto_service(void);

/* Emit a response carrying only the result code: "<cmd>,<id>,<result>". */
void proto_send_result(uint32_t cmd, uint32_t id, uint8_t result);

/* Finalize a response writer: send its line, or log an over-long refusal. */
void proto_send_writer(proto_csv_writer_t *w);

/* Finalize a response writer: send its line, or answer INTERNAL on a
 * serialization failure (overflow).  Used by the read-only STATE handlers. */
void proto_send_writer_checked(uint32_t cmd, uint32_t id, proto_csv_writer_t *w);

/* Send an explicit-length payload plus a single LF (AMB31).  The payload is not
 * NUL-terminated and must not be read past `len`. */
void proto_send_payload(const char *payload, size_t len);

/* Emit a cached response: the full payload when present, else the result-only
 * line.  LF is appended exactly once. */
void proto_send_recorded(uint32_t cmd, uint32_t id, uint8_t result,
                         const char *payload, uint16_t payload_len);

/* ── Dispatch (proto_dispatch.c) ──────────────────────────────── */

void proto_dispatch_line(const char *line);
/* A line that failed framing: recover cmd/id for correlation, or answer the
 * uncorrelated sentinel.  Never routes to a handler. */
void proto_dispatch_malformed(const char *line);
void proto_handle_handshake(uint32_t id, const proto_csv_field_t *fields, int n);

/* ── Handlers ─────────────────────────────────────────────────── */

void proto_handle_state_device(uint32_t id, const proto_csv_field_t *fields, int n);
void proto_handle_state_environment(uint32_t id, const proto_csv_field_t *fields, int n);
void proto_handle_state_vibration(uint32_t id, const proto_csv_field_t *fields, int n);
void proto_handle_state_orientation(uint32_t id, const proto_csv_field_t *fields, int n);
void proto_handle_reset(uint32_t id, const proto_csv_field_t *fields, int n);
void proto_handle_bootloader(uint32_t id, const proto_csv_field_t *fields, int n);
