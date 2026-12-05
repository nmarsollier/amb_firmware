/* Proto — proto_line.c — CSV line framing (pure, no ESP-IDF). */
#include "proto_line.h"

#include <string.h>

void proto_line_reset(proto_line_parser_t *p) {
    memset(p, 0, sizeof(*p));
}

void proto_line_abandon(proto_line_parser_t *p, proto_line_emit_fn emit) {
    /* The idle timeout abandons a stuck partial line.  Deliver its buffered
     * prefix as a malformed line first (for correlation / handshake
     * revocation), then discard the remainder up to the next LF.  A lone
     * pending CR (no buffered content) is still delivered as an empty malformed
     * line, which the dispatcher answers with the uncorrelated sentinel. */
    if (p->len > 0 || p->saw_cr) {
        p->buf[p->len] = '\0';
        if (emit != NULL) {
            emit(p->buf, false);
        }
    }
    p->len = 0;
    p->saw_cr = false;
    p->skipping = true;
}

/* Emit the buffered prefix as an invalid line and discard the rest. */
static void proto_line_reject(proto_line_parser_t *p, proto_line_emit_fn emit) {
    p->buf[p->len] = '\0';
    if (emit != NULL) {
        emit(p->buf, false);
    }
    p->len = 0;
    p->saw_cr = false;
    p->skipping = true;
}

proto_line_result_t proto_line_feed(proto_line_parser_t *p,
                                    const uint8_t *data, size_t len,
                                    proto_line_emit_fn emit) {
    proto_line_result_t result = PROTO_LINE_OK;

    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];

        if (p->skipping) {
            if (b == '\n') {
                p->skipping = false;
            }
            continue;
        }

        if (b == '\0') {
            proto_line_reject(p, emit);
            if (result == PROTO_LINE_OK) result = PROTO_LINE_EMBEDDED_NUL;
            continue;
        }

        if (b == '\n') {
            p->saw_cr = false;
            p->buf[p->len] = '\0';
            if (emit != NULL) {
                emit(p->buf, true);
            }
            p->len = 0;
            continue;
        }

        if (b == '\r') {
            if (p->saw_cr) {
                /* Two CRs — the second is not followed by LF. */
                proto_line_reject(p, emit);
                if (result == PROTO_LINE_OK) result = PROTO_LINE_BAD_CR;
            } else {
                p->saw_cr = true;
            }
            continue;
        }

        if (p->saw_cr) {
            /* A CR followed by a byte that is not LF. */
            proto_line_reject(p, emit);
            if (result == PROTO_LINE_OK) result = PROTO_LINE_BAD_CR;
            continue;
        }

        if (p->len >= PROTO_MAX_LINE) {
            proto_line_reject(p, emit);
            if (result == PROTO_LINE_OK) result = PROTO_LINE_OVERSIZE;
            continue;
        }

        p->buf[p->len++] = (char) b;
    }

    return result;
}
