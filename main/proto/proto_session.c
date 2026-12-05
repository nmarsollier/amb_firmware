/* Proto — proto_session.c — boot identity, handshake gate and idempotency.
 *
 * `boot_id` is a random value drawn once per boot so the gateway can detect a
 * restart.  `handshake_done` gates every non-handshake command.  The bounded
 * idempotency ring remembers each recorded command's (id, cmd, result) and —
 * for STATE_VIBRATION — the full serialized response payload, so a retried
 * request replays it without re-consuming the accumulators and a reused id
 * under a different command is rejected.  The ring and the handshake gate are
 * cleared on disconnect.
 *
 * Only STATE_VIBRATION, RESET and BOOTLOADER are recorded; reads without a side
 * effect are never recorded, but the collision check still runs for every
 * command.
 */
#include "proto_internal.h"

#include <string.h>

#include "esp_log.h"
#include "esp_random.h"

#include "freertos/FreeRTOS.h"

static const char *TAG = "PROTO_SESSION";

#define PROTO_SEEN_IDS 8

static uint32_t s_boot_id;
static bool s_handshake_done;

/* Circular ring of recorded ids and their results.  `s_seen_next` is the next
 * slot to overwrite (the oldest once the ring is full).  AMB commands take no
 * arguments, so there is no argument vector to store.  `cmd` is kept at full
 * width so distinct commands never alias in the ring.  `resp` holds the full
 * serialized response payload (no LF, no NUL) for STATE_VIBRATION replay; it is
 * empty (resp_len == 0) for result-only entries (RESET/BOOTLOADER). */
typedef struct {
    uint32_t id;
    uint32_t cmd;
    uint8_t result;
    uint16_t resp_len;
    char resp[PROTO_MAX_LINE];
} proto_seen_slot_t;

/* Cache footprint (§9): 523 field bytes + 1 alignment pad = 524 bytes per
 * slot; the whole ring is 8 × 524 = 4192 bytes.  Keep this in sync with §9. */
_Static_assert(sizeof(proto_seen_slot_t) == 524,
               "proto_seen_slot_t layout changed; update §9");

static proto_seen_slot_t s_seen[PROTO_SEEN_IDS];
static uint32_t s_seen_len;
static uint32_t s_seen_next;
static portMUX_TYPE s_seen_lock = portMUX_INITIALIZER_UNLOCKED;

void proto_session_init(void) {
    s_boot_id = esp_random();
    s_handshake_done = false;

    s_seen_len = 0;
    s_seen_next = 0;

    ESP_LOGI(TAG, "boot_id=%lu", (unsigned long) s_boot_id);
}

uint32_t proto_boot_id(void) {
    return s_boot_id;
}

bool proto_session_handshake_done(void) {
    return s_handshake_done;
}

void proto_session_mark_handshake(void) {
    s_handshake_done = true;
}

void proto_session_invalidate(void) {
    s_handshake_done = false;
}

void proto_session_reset(void) {
    s_handshake_done = false;

    portENTER_CRITICAL(&s_seen_lock);
    s_seen_len = 0;
    s_seen_next = 0;
    portEXIT_CRITICAL(&s_seen_lock);
}

/* ── Idempotency ────────────────────────────────────────────────── */

proto_idem_result_t proto_action_lookup(uint32_t id, uint32_t cmd,
                                        uint8_t *result_out,
                                        const char **payload_out,
                                        uint16_t *payload_len_out) {
    if (id == 0) {
        return PROTO_IDEM_MISS;
    }

    portENTER_CRITICAL(&s_seen_lock);
    for (uint32_t i = 0; i < s_seen_len; i++) {
        if (s_seen[i].id == id) {
            if (s_seen[i].cmd == cmd) {
                if (result_out != NULL) {
                    *result_out = s_seen[i].result;
                }
                if (payload_out != NULL) {
                    *payload_out = (s_seen[i].resp_len > 0) ? s_seen[i].resp : NULL;
                }
                if (payload_len_out != NULL) {
                    *payload_len_out = s_seen[i].resp_len;
                }
                portEXIT_CRITICAL(&s_seen_lock);
                return PROTO_IDEM_REPLAY;
            }
            portEXIT_CRITICAL(&s_seen_lock);
            return PROTO_IDEM_COLLISION;
        }
    }
    portEXIT_CRITICAL(&s_seen_lock);
    return PROTO_IDEM_MISS;
}

bool proto_id_collides(uint32_t id, uint32_t cmd) {
    if (id == 0) {
        return false;
    }

    portENTER_CRITICAL(&s_seen_lock);
    for (uint32_t i = 0; i < s_seen_len; i++) {
        if (s_seen[i].id == id && s_seen[i].cmd != cmd) {
            portEXIT_CRITICAL(&s_seen_lock);
            return true;
        }
    }
    portEXIT_CRITICAL(&s_seen_lock);
    return false;
}

void proto_action_record(uint32_t id, uint32_t cmd, uint8_t result,
                         const char *payload, uint16_t payload_len) {
    if (id == 0) {
        return;
    }
    if (payload != NULL && payload_len > PROTO_MAX_LINE) {
        return;   /* defensive: a payload must fit the slot */
    }

    portENTER_CRITICAL(&s_seen_lock);

    /* A cached entry is immutable: an id already in the ring keeps its original
     * response for its whole stay in the cache (record is only ever called on a
     * MISS, so a re-record is a no-op). */
    for (uint32_t i = 0; i < s_seen_len; i++) {
        if (s_seen[i].id == id) {
            portEXIT_CRITICAL(&s_seen_lock);
            return;
        }
    }

    proto_seen_slot_t *slot = &s_seen[s_seen_next];
    slot->id = id;
    slot->cmd = cmd;
    slot->result = result;
    if (payload != NULL && payload_len > 0) {
        slot->resp_len = payload_len;
        memcpy(slot->resp, payload, payload_len);
    } else {
        slot->resp_len = 0;
    }
    s_seen_next = (s_seen_next + 1) % PROTO_SEEN_IDS;
    if (s_seen_len < PROTO_SEEN_IDS) {
        s_seen_len++;
    }

    portEXIT_CRITICAL(&s_seen_lock);
}

bool proto_action_admit(uint32_t cmd, uint32_t id) {
    uint8_t result = 0;
    const char *payload = NULL;
    uint16_t payload_len = 0;
    proto_idem_result_t r = proto_action_lookup(id, cmd, &result, &payload,
                                                &payload_len);
    if (r == PROTO_IDEM_REPLAY) {
        proto_send_recorded(cmd, id, result, payload, payload_len);
        return false;
    }
    if (r == PROTO_IDEM_COLLISION) {
        proto_send_result(cmd, id, PROTO_RESULT_INVALID_REQUEST);
        return false;
    }
    return true;
}
