/* Proto — proto_dispatch.c — parse cmd/id and route a CSV line to its handler.
 *
 * cmd and id are recovered independently: a line whose command is identifiable
 * but whose id is not, or vice versa, is answered with the uncorrelated sentinel
 * `0,0,1`.  A failed or incompatible HANDSHAKE revokes authorization (E168) and
 * is itself subject to cached-id collision rejection (E171).  Every other
 * command is refused with HANDSHAKE_REQUIRED before a successful handshake.
 */
#include "proto_internal.h"

void proto_handle_handshake(uint32_t id, const proto_csv_field_t *fields, int n) {
    uint32_t client_proto = 0;

    if (n != 3 || !proto_csv_field_u32(&fields[2], &client_proto)) {
        proto_session_invalidate();
        proto_send_result(PROTO_CMD_HANDSHAKE, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    if (client_proto != PROTO_VERSION) {
        proto_session_invalidate();
        char buf[PROTO_RESPONSE_BUF_SIZE];
        proto_csv_writer_t w;
        proto_csv_writer_init(&w, buf, sizeof(buf));
        proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_HANDSHAKE,
                                (unsigned long) id,
                                PROTO_RESULT_INCOMPATIBLE_PROTOCOL);
        proto_csv_put_enum(&w, PROTO_VERSION);
        proto_send_writer(&w);
        return;
    }

    /* Build and validate the compatible response first; only a fully-serialised
     * (non-overflow) response authorizes the session. */
    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_HANDSHAKE,
                            (unsigned long) id, PROTO_RESULT_OK);
    proto_csv_put_enum(&w, PROTO_VERSION);
    proto_csv_put_enum(&w, AMB_DEVICE_TYPE);
    proto_csv_put_text(&w, AMB_DEVICE_ID, PROTO_TEXT_MAX_DEVICE_ID);
    proto_csv_put_text(&w, AMB_FIRMWARE_VERSION, PROTO_TEXT_MAX_FIRMWARE_VERSION);
    proto_csv_put_u32(&w, proto_boot_id());

    if (w.overflow) {
        /* Serialization failure (distinct from a physical TX failure): revoke
         * any prior authorization and answer INTERNAL; the idempotency cache is
         * left untouched. */
        proto_session_invalidate();
        proto_send_result(PROTO_CMD_HANDSHAKE, id, PROTO_RESULT_INTERNAL);
        return;
    }

    proto_session_mark_handshake();
    proto_send_writer(&w);
}

/* A line that failed framing (NUL / bad CR / over-long): recover cmd/id for
 * correlation, or answer the uncorrelated sentinel.  Never routes to a handler
 * — the line is incomplete and must not be executed. */
void proto_dispatch_malformed(const char *line) {
    proto_csv_field_t fields[PROTO_CSV_MAX_FIELDS];
    int n = proto_csv_split(line, fields, PROTO_CSV_MAX_FIELDS);

    uint32_t cmd = 0;
    uint32_t id = 0;
    /* The buffered prefix of a framing-failed line ends in an interrupted
     * field.  A field is only "complete" when a comma follows it in the prefix:
     * cmd at >= 2 fields, id at >= 3 fields (E182). */
    bool cmd_complete = (n >= 2) && proto_csv_field_u32(&fields[0], &cmd);
    bool id_complete = (n >= 3) && proto_csv_field_u32(&fields[1], &id);

    if (cmd_complete && cmd == PROTO_CMD_HANDSHAKE) {
        proto_session_invalidate();
    }

    if (!cmd_complete || !id_complete) {
        proto_send_result(0, 0, PROTO_RESULT_INVALID_REQUEST);
        return;
    }
    proto_send_result(cmd, id, PROTO_RESULT_INVALID_REQUEST);
}

void proto_dispatch_line(const char *line) {
    proto_csv_field_t fields[PROTO_CSV_MAX_FIELDS];
    int n = proto_csv_split(line, fields, PROTO_CSV_MAX_FIELDS);

    uint32_t cmd = 0;
    uint32_t id = 0;
    bool cmd_ok = (n >= 1) && proto_csv_field_u32(&fields[0], &cmd);
    bool id_ok = (n >= 2) && proto_csv_field_u32(&fields[1], &id);

    if (!cmd_ok) {
        proto_send_result(0, 0, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    if (cmd == PROTO_CMD_HANDSHAKE) {
        if (!id_ok) {
            proto_session_invalidate();
            proto_send_result(0, 0, PROTO_RESULT_INVALID_REQUEST);
            return;
        }
        if (proto_id_collides(id, PROTO_CMD_HANDSHAKE)) {
            proto_session_invalidate();
            proto_send_result(PROTO_CMD_HANDSHAKE, id, PROTO_RESULT_INVALID_REQUEST);
            return;
        }
        proto_handle_handshake(id, fields, n);
        return;
    }

    if (!id_ok) {
        proto_send_result(0, 0, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    if (!proto_session_handshake_done()) {
        proto_send_result(cmd, id, PROTO_RESULT_HANDSHAKE_REQUIRED);
        return;
    }

    /* A cached id reused under a different command is a collision, even for
     * commands outside the action cache (reads, future config/control).  `cmd`
     * is compared at full width so distinct commands never alias. */
    if (proto_id_collides(id, cmd)) {
        proto_send_result(cmd, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    switch (cmd) {
    case PROTO_CMD_STATE_DEVICE:      proto_handle_state_device(id, fields, n); break;
    case PROTO_CMD_STATE_ENVIRONMENT: proto_handle_state_environment(id, fields, n); break;
    case PROTO_CMD_STATE_VIBRATION:   proto_handle_state_vibration(id, fields, n); break;
    case PROTO_CMD_STATE_ORIENTATION: proto_handle_state_orientation(id, fields, n); break;
    case PROTO_CMD_RESET:             proto_handle_reset(id, fields, n); break;
    case PROTO_CMD_BOOTLOADER:        proto_handle_bootloader(id, fields, n); break;
    default:
        proto_send_result(cmd, id, PROTO_RESULT_INVALID_REQUEST);
        break;
    }
}
