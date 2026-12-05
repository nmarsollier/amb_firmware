#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Pure CSV field parsing, response serialization and the stable wire constants
 * (PROTO01 AMB §4–§8).  No ESP-IDF, no sensors: these are the grammar
 * primitives the dispatcher and handlers compose, and the unit tests exercise
 * directly on the host.
 */

/* Wire protocol version (CSV). */
#define PROTO_VERSION 2

/* Stable command ids (§5). */
#define PROTO_CMD_HANDSHAKE         0
/* 1 is reserved (CAPABILITIES) — no command, answered INVALID_REQUEST. */
#define PROTO_CMD_STATE_DEVICE      2
#define PROTO_CMD_STATE_ENVIRONMENT 3
#define PROTO_CMD_STATE_VIBRATION   4
#define PROTO_CMD_STATE_ORIENTATION 5
#define PROTO_CMD_RESET             17
#define PROTO_CMD_BOOTLOADER        24

/* Stable result codes (§8). */
#define PROTO_RESULT_OK                    0
#define PROTO_RESULT_INVALID_REQUEST       1
#define PROTO_RESULT_HANDSHAKE_REQUIRED    2
#define PROTO_RESULT_INCOMPATIBLE_PROTOCOL 3
#define PROTO_RESULT_INTERNAL              4

/* Maximum fields parsed from a request line.  The largest AMB request is
 * HANDSHAKE (cmd, id, client_proto = 3 fields); 4 leaves room to detect a
 * trailing extra field. */
#define PROTO_CSV_MAX_FIELDS 4

/* Field-specific decoded text bounds (§9).  Enforced by both the encoder (a
 * value longer than its bound refuses the response) and the decoder (the decode
 * buffer is sized to the bound). */
#define PROTO_TEXT_MAX_DEVICE_ID        16
#define PROTO_TEXT_MAX_FIRMWARE_VERSION 32

typedef struct {
    const char *start;
    size_t len;
} proto_csv_field_t;

/* Split a line into comma-separated fields, storing up to `max`.  Returns the
 * number of fields stored (capped at `max`; further fields exist but are not
 * returned), or -1 when the arguments are invalid.  Empty fields (leading,
 * trailing or doubled comma) are preserved with `len == 0` so the field parsers
 * can reject them. */
int proto_csv_split(const char *line, proto_csv_field_t *fields, size_t max);

/*
 * Strict numeric field parsers.  Each returns false (and writes nothing) on a
 * malformed, out-of-range, non-finite or overflow value.  Grammar per §10.2:
 * unsigned `[0-9]+`, signed `-?[0-9]+`, float `-?[0-9]+(\.[0-9]+)?` (no `+`,
 * no exponent).  Leading zeros are permitted.
 */
bool proto_csv_field_u32(const proto_csv_field_t *f, uint32_t *out);
bool proto_csv_field_u64(const proto_csv_field_t *f, uint64_t *out);
bool proto_csv_field_i64(const proto_csv_field_t *f, int64_t *out);
bool proto_csv_field_i32(const proto_csv_field_t *f, int32_t *out);
bool proto_csv_field_f32(const proto_csv_field_t *f, float *out);

/* Percent-decode a text field into `out` (NUL-terminated).  Only the four
 * reserved escapes (%2C %25 %0A %0D) are accepted; any other escape, an
 * embedded NUL, or a decoded length that does not fit `cap` is rejected. */
bool proto_csv_decode_text(const proto_csv_field_t *f, char *out, size_t cap);

/* Bounded response writer — snprintf-based with truncation detection. */
typedef struct {
    char *buf;
    size_t cap;   /* buffer size including the terminating NUL */
    size_t len;   /* bytes written so far, excluding NUL */
    bool overflow;
} proto_csv_writer_t;

void proto_csv_writer_init(proto_csv_writer_t *w, char *buf, size_t cap);

/* Append formatted text.  Sets `overflow` (and stops writing) on truncation. */
void proto_csv_writer_append(proto_csv_writer_t *w, const char *fmt, ...);

/* Append typed fields, each prefixed with a comma when not the first field. */
void proto_csv_put_u32(proto_csv_writer_t *w, uint32_t v);
void proto_csv_put_u64(proto_csv_writer_t *w, uint64_t v);
void proto_csv_put_i64(proto_csv_writer_t *w, int64_t v);
void proto_csv_put_i32(proto_csv_writer_t *w, int32_t v);
/* A non-finite value is treated as a serialization failure (overflow), never
 * emitted as `nan`/`inf` (§11). */
void proto_csv_put_f32(proto_csv_writer_t *w, float v, int decimals);
void proto_csv_put_enum(proto_csv_writer_t *w, int v);
void proto_csv_put_bool(proto_csv_writer_t *w, bool v);
/* Append a text field (comma-prefixed).  The value is validated (UTF-8, no
 * control bytes, decoded length within `max_decoded`) and percent-encodes the
 * reserved bytes.  On violation the writer is marked over-long and the response
 * is refused. */
void proto_csv_put_text(proto_csv_writer_t *w, const char *s, size_t max_decoded);
