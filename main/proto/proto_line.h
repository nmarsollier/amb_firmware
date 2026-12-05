#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * CSV line framing — assembles LF-terminated lines from a raw byte stream.
 *
 * Pure (no ESP-IDF, no hardware): the CDC RX task feeds bytes here and the
 * caller receives complete lines.  A USB read is never a message boundary.
 *
 * Rules (PROTO01 §10.1): a line ends with LF; CR immediately before LF is
 * discarded (CRLF); any other CR, an embedded NUL, or a line longer than
 * PROTO_MAX_LINE is a framing error.  On such an error the buffered prefix is
 * still delivered (marked invalid) so the dispatcher can recover the command/id
 * for correlation, and the rest of the line is discarded up to the next LF.
 */

/* Maximum payload bytes in one line, excluding CR, LF and the terminating NUL. */
#define PROTO_MAX_LINE 512

/* Framing outcome for one feed call. */
typedef enum {
    PROTO_LINE_OK = 0,        /* no error this feed (lines may have been emitted) */
    PROTO_LINE_OVERSIZE,      /* a line exceeded PROTO_MAX_LINE (discarded to LF) */
    PROTO_LINE_EMBEDDED_NUL,  /* a NUL byte appeared before LF */
    PROTO_LINE_BAD_CR,        /* a CR not immediately followed by LF */
} proto_line_result_t;

typedef struct {
    char buf[PROTO_MAX_LINE + 1];
    size_t len;
    bool saw_cr;     /* last accepted byte was CR (awaiting LF) */
    bool skipping;   /* discarding a rejected line until the next LF */
} proto_line_parser_t;

/*
 * Callback invoked with each emitted line (NUL-terminated).  `valid` is true for
 * a complete LF-terminated line and false for the buffered prefix of a line that
 * failed framing (NUL / bad CR / over-long), still delivered for correlation.
 */
typedef void (*proto_line_emit_fn)(const char *line, bool valid);

void proto_line_reset(proto_line_parser_t *p);

/*
 * Feed received bytes.  Emits every complete or failed line through `emit`.
 * Returns the first framing error seen in this call (or OK).
 */
proto_line_result_t proto_line_feed(proto_line_parser_t *p,
                                    const uint8_t *data, size_t len,
                                    proto_line_emit_fn emit);

/*
 * Abandon the partial line currently buffered after the idle timeout.  The
 * buffered prefix is emitted as a malformed line so the dispatcher can recover
 * cmd/id for correlation (or answer the uncorrelated sentinel) and revoke
 * authorization for an identifiable HANDSHAKE; the remainder is then discarded
 * up to and including the next LF, so the continuation of a stuck line is never
 * interpreted as a new command.
 */
void proto_line_abandon(proto_line_parser_t *p, proto_line_emit_fn emit);
