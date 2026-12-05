/*
 * PROTO01 AMB dispatch unit tests — handshake, session lifecycle, idempotency
 * ring (with STATE_VIBRATION payload replay), all six command handlers,
 * malformed/timeout correlation and recovery, over the real proto
 * framing/dispatch/session/handlers with the ESP/CDC and sensor layers stubbed
 * (see stubs.c).  No hardware.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "proto_internal.h"
#include "environment.h"
#include "vibration.h"
#include "esp_system.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

extern const char *stub_response(void);
extern const char *stub_response_at(int i);
extern int stub_response_count(void);
extern void stub_response_clear(void);
extern void stub_set_time(int64_t us);
extern void stub_set_tx_fail(bool fail);
extern void stub_reset_sensors(void);
extern void stub_set_sht31(bool present);
extern void stub_set_environment(EnvironmentReading e, bool valid);
extern void stub_set_vibration(bool enabled, bool healthy, VibrationReading r);
extern void stub_set_orientation(OrientationReading o);
extern void stub_set_reset_reason(esp_reset_reason_t r);
extern int g_take_reading_calls;
extern int g_reset_calls;
extern int g_timer_create_calls;
extern int g_timer_delete_calls;
extern int g_prepare_download_calls;
extern bool g_force_download_boot_set;
extern void stub_set_timer_create_fail(bool fail);
extern void stub_set_timer_start_fail(bool fail);
extern void stub_set_prepare_download_fail(bool fail);
extern void stub_fire_timer(void);

/* Feed a full LF-terminated line through the framing + dispatch and return the
 * captured (latest) response. */
static const char *send(const char *line) {
    stub_response_clear();
    proto_feed((const uint8_t *) line, strlen(line));
    return stub_response();
}

/* Feed a handshake (id 1, proto 2) and return the captured response. */
static void handshake(void) {
    proto_feed((const uint8_t *) "0,1,2\n", 6);
}

static void reset_session(void) {
    proto_session_init();   /* boot_id, handshake flag and idempotency ring */
    proto_frame_reset();    /* line parser */
    proto_service();        /* capture the session epoch (pre-drain service) */
    stub_reset_sensors();   /* sensors + counters + timer state */
    stub_response_clear();
    stub_set_time(0);
    stub_set_tx_fail(false);
}

/* ── handshake ──────────────────────────────────────────────────── */

static void test_handshake_compatible(void) {
    reset_session();
    CHECK(strcmp(send("0,1,2\n"), "0,1,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(proto_session_handshake_done());
}

static void test_handshake_incompatible(void) {
    reset_session();
    CHECK(strcmp(send("0,1,1\n"), "0,1,3,2\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_handshake_malformed(void) {
    reset_session();
    CHECK(strcmp(send("0,1\n"), "0,1,1\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_handshake_gate(void) {
    reset_session();
    CHECK(strcmp(send("2,1\n"), "2,1,2\n") == 0); /* HANDSHAKE_REQUIRED */
}

static void test_handshake_revoke(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(proto_session_handshake_done());
    send("0,2,1\n");                       /* incompatible → revoke */
    CHECK(!proto_session_handshake_done());
    CHECK(strcmp(send("2,3\n"), "2,3,2\n") == 0);
}

static void test_handshake_malformed_id_revokes(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(proto_session_handshake_done());
    send("0,abc\n");                       /* id unparseable → revoke */
    CHECK(!proto_session_handshake_done());
    CHECK(strcmp(send("2,3\n"), "2,3,2\n") == 0);
}

static void test_handshake_collision(void) {
    reset_session();
    send("0,1,2\n");
    proto_action_record(5, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    CHECK(strcmp(send("0,5,2\n"), "0,5,1\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_cache_survives_handshake_revoke(void) {
    reset_session();
    send("0,1,2\n");
    proto_action_record(7, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    send("0,2,1\n");                       /* incompatible → revoke */
    CHECK(!proto_session_handshake_done());
    send("0,3,2\n");                       /* valid → re-authorize */
    CHECK(proto_session_handshake_done());
    CHECK(strcmp(send("0,7,2\n"), "0,7,1\n") == 0); /* id=7 still cached → collide */
}

/* ── idempotency ring (indexed by id, full-width cmd) ───────────── */

static void test_ring_record_and_replay(void) {
    reset_session();
    uint8_t result = 0;
    const char *payload = NULL;
    uint16_t payload_len = 0;
    proto_action_record(9, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    CHECK(proto_action_lookup(9, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_REPLAY && result == PROTO_RESULT_OK && payload == NULL);
    CHECK(proto_action_lookup(9, PROTO_CMD_BOOTLOADER, &result, &payload, &payload_len)
          == PROTO_IDEM_COLLISION);
    CHECK(proto_action_lookup(10, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_MISS);
    CHECK(!proto_id_collides(10, PROTO_CMD_RESET));
    CHECK(proto_id_collides(9, PROTO_CMD_BOOTLOADER));
}

static void test_ring_immutable(void) {
    reset_session();
    uint8_t result = 0;
    const char *payload = NULL;
    uint16_t payload_len = 0;
    proto_action_record(9, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    proto_action_record(9, PROTO_CMD_RESET, PROTO_RESULT_INTERNAL, NULL, 0); /* no-op */
    CHECK(proto_action_lookup(9, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_REPLAY && result == PROTO_RESULT_OK);
}

static void test_ring_id_zero(void) {
    reset_session();
    uint8_t result = 0;
    const char *payload = NULL;
    uint16_t payload_len = 0;
    proto_action_record(0, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    CHECK(proto_action_lookup(0, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_MISS);
    CHECK(!proto_id_collides(0, PROTO_CMD_RESET));
}

static void test_ring_eviction(void) {
    reset_session();
    uint8_t result = 0;
    const char *payload = NULL;
    uint16_t payload_len = 0;
    for (uint32_t i = 1; i <= 8; i++) {
        proto_action_record(i, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    }
    proto_action_record(9, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0); /* evicts id=1 */
    CHECK(proto_action_lookup(1, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_MISS);
    CHECK(proto_action_lookup(9, PROTO_CMD_RESET, &result, &payload, &payload_len)
          == PROTO_IDEM_REPLAY);
    for (uint32_t i = 2; i <= 8; i++) {
        CHECK(proto_action_lookup(i, PROTO_CMD_RESET, &result, &payload, &payload_len)
              == PROTO_IDEM_REPLAY);
    }
}

/* ── malformed payload / correlation ────────────────────────────── */

static void test_frame_bad_cr_correlation(void) {
    reset_session();
    CHECK(strcmp(send("1,2\rx\n"), "0,0,1\n") == 0);
    CHECK(strcmp(send("1,2,3\rx\n"), "1,2,1\n") == 0);
}

static void test_malformed_unrecoverable(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(proto_session_handshake_done());
    CHECK(strcmp(send("abc,def\n"), "0,0,1\n") == 0);
    CHECK(proto_session_handshake_done()); /* unrecoverable cmd → no revoke */
}

static void test_handshake_malformed_by_framing(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(proto_session_handshake_done());
    const uint8_t line[] = { '0', ',', '1', ',', '2', '\0', 'x', '\n' };
    stub_response_clear();
    proto_feed(line, sizeof(line));
    CHECK(strcmp(stub_response_at(0), "0,1,1\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_reserved_id(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(strcmp(send("1,2\n"), "1,2,1\n") == 0); /* reserved CAPABILITIES id */
}

static void test_unknown_command(void) {
    reset_session();
    send("0,1,2\n");
    CHECK(strcmp(send("99,2\n"), "99,2,1\n") == 0);
}

/* ── timeout: correlation, revocation and recovery ──────────────── */

static void test_timeout_uncorrelated(void) {
    reset_session();
    send("0,1,2\n");
    proto_feed((const uint8_t *) "0", 1);
    stub_set_time(2 * 1000 * 1000);
    stub_response_clear();
    proto_feed((const uint8_t *) "9\n", 2);
    CHECK(strcmp(stub_response_at(0), "0,0,1\n") == 0);
    CHECK(proto_session_handshake_done());
}

static void test_timeout_correlated(void) {
    reset_session();
    send("0,1,2\n");
    proto_feed((const uint8_t *) "0,1,2", 5);
    stub_set_time(2 * 1000 * 1000);
    stub_response_clear();
    proto_feed((const uint8_t *) "9\n", 2);
    CHECK(strcmp(stub_response_at(0), "0,1,1\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_pending_cr_timeout(void) {
    reset_session();
    send("0,1,2\n");
    proto_feed((const uint8_t *) "0,1\r", sizeof("0,1\r") - 1);
    stub_set_time(2 * 1000 * 1000);
    stub_response_clear();
    proto_feed((const uint8_t *) "9\n", sizeof("9\n") - 1);
    CHECK(strcmp(stub_response_at(0), "0,0,1\n") == 0);
    CHECK(!proto_session_handshake_done());
}

static void test_lone_cr_timeout(void) {
    reset_session();
    send("0,1,2\n");
    proto_feed((const uint8_t *) "\r", sizeof("\r") - 1);
    stub_set_time(2 * 1000 * 1000);
    stub_response_clear();
    proto_feed((const uint8_t *) "9\n", sizeof("9\n") - 1);
    CHECK(strcmp(stub_response_at(0), "0,0,1\n") == 0);
    CHECK(proto_session_handshake_done());

    proto_feed((const uint8_t *) "0,9,2\n", sizeof("0,9,2\n") - 1);
    CHECK(strcmp(stub_response_at(1), "0,9,0,2,1,amb,0.1.0,3735928559\n") == 0);
}

static void test_timeout_recovery(void) {
    reset_session();
    send("0,1,2\n");

    proto_feed((const uint8_t *) "0", 1);

    stub_set_time(2 * 1000 * 1000);
    stub_response_clear();
    proto_feed((const uint8_t *) "0,9,2\n", 6);
    CHECK(strcmp(stub_response_at(0), "0,0,1\n") == 0);
    CHECK(stub_response_count() == 1);

    proto_feed((const uint8_t *) "0,9,2\n", 6);
    CHECK(strcmp(stub_response_at(1), "0,9,0,2,1,amb,0.1.0,3735928559\n") == 0);
}

/* ── session teardown vs authorization invalidation ─────────────── */

static void test_teardown_vs_invalidation(void) {
    reset_session();
    send("0,1,2\n");
    proto_action_record(5, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);

    proto_session_invalidate();
    CHECK(!proto_session_handshake_done());
    CHECK(proto_action_lookup(5, PROTO_CMD_RESET, NULL, NULL, NULL) == PROTO_IDEM_REPLAY);

    proto_session_reset();
    CHECK(!proto_session_handshake_done());
    CHECK(proto_action_lookup(5, PROTO_CMD_RESET, NULL, NULL, NULL) == PROTO_IDEM_MISS);
}

/* ── physical TX failure ────────────────────────────────────────── */

static void test_tx_failure(void) {
    reset_session();
    stub_set_tx_fail(true);
    CHECK(strcmp(send("0,1,2\n"), "") == 0);
    CHECK(proto_session_handshake_done());
    stub_set_tx_fail(false);
    CHECK(strcmp(send("0,1,2\n"), "0,1,0,2,1,amb,0.1.0,3735928559\n") == 0);
}

/* ── complete wire contract (all six commands, healthy state) ───── */

typedef struct {
    const char *name;
    const char *request;
    const char *expected;
} wire_case_t;

static const wire_case_t k_wire_cases[] = {
    { "STATE_DEVICE", "2,2\n", "2,2,0,0,0,0,3735928559\n" },
    { "STATE_ENVIRONMENT", "3,2\n", "3,2,0,0,1,18.42,55.10,9.31\n" },
    { "STATE_VIBRATION", "4,2\n",
      "4,2,0,0,1,100,2.130,1.870,3.010,4.130,8.400,6.200,12.700,16.300,"
      "340.200,291.400,512.700,680.900,1240.500,980.100,2100.300,2600.800,0\n" },
    { "STATE_ORIENTATION", "5,2\n", "5,2,0,0,-20.70,41.41,-0.353,0.661,0.662\n" },
    { "RESET", "17,2\n", "17,2,0\n" },
    { "BOOTLOADER", "24,2\n", "24,2,0\n" },
};

static void test_wire_contract(void) {
    for (size_t i = 0; i < sizeof(k_wire_cases) / sizeof(k_wire_cases[0]); i++) {
        reset_session();
        handshake();
        const char *got = send(k_wire_cases[i].request);
        if (strcmp(got, k_wire_cases[i].expected) != 0) {
            printf("FAIL wire case %s:\n  got:  %s\n  want: %s",
                   k_wire_cases[i].name, got, k_wire_cases[i].expected);
            g_failures++;
        }
        g_checks++;
    }
}

/* ── STATE_ENVIRONMENT edge cases ───────────────────────────────── */

static void test_environment_sensor_absent(void) {
    reset_session();
    handshake();
    stub_set_sht31(false);
    CHECK(strcmp(send("3,2\n"), "3,2,0,1,0,0.00,0.00,0.00\n") == 0);
}

static void test_environment_sensor_fault(void) {
    reset_session();
    handshake();
    EnvironmentReading e = { .ambient_c = 0.0f, .humidity_pct = 0.0f,
                             .dew_point_c = 0.0f, .valid = false };
    stub_set_environment(e, false);
    CHECK(strcmp(send("3,2\n"), "3,2,0,2,0,0.00,0.00,0.00\n") == 0);
}

static void test_environment_dew_invalid(void) {
    reset_session();
    handshake();
    EnvironmentReading e = { .ambient_c = 20.0f, .humidity_pct = 0.0f,
                             .dew_point_c = NAN, .valid = true };
    stub_set_environment(e, true);
    CHECK(strcmp(send("3,2\n"), "3,2,0,0,0,20.00,0.00,0.00\n") == 0);
}

/* ── STATE_VIBRATION edge cases ─────────────────────────────────── */

/* The 16 telemetry floats padded to "0.000" plus the iso_zone "0", for the
 * invalid (error/valid) cases.  Written as literals, independent of the
 * production encoder. */
#define VIB_PADDING \
    ",0.000,0.000,0.000,0.000" \
    ",0.000,0.000,0.000,0.000" \
    ",0.000,0.000,0.000,0.000" \
    ",0.000,0.000,0.000,0.000" \
    ",0"

static void test_vibration_no_samples(void) {
    reset_session();
    handshake();
    VibrationReading r = { .valid = false };
    stub_set_vibration(true, true, r);
    CHECK(strcmp(send("4,2\n"), "4,2,0,0,0,0" VIB_PADDING "\n") == 0);
}

static void test_vibration_sensor_absent(void) {
    reset_session();
    handshake();
    VibrationReading r = { .valid = false };
    stub_set_vibration(false, false, r);
    CHECK(strcmp(send("4,2\n"), "4,2,0,1,0,0" VIB_PADDING "\n") == 0);
}

static void test_vibration_sensor_fault(void) {
    reset_session();
    handshake();
    VibrationReading r = { .valid = false };
    stub_set_vibration(true, false, r);
    CHECK(strcmp(send("4,2\n"), "4,2,0,2,0,0" VIB_PADDING "\n") == 0);
}

/* ── STATE_VIBRATION idempotency ────────────────────────────────── */

static void test_vibration_single_execution(void) {
    reset_session();
    handshake();
    const char *expected =
        "4,2,0,0,1,100,2.130,1.870,3.010,4.130,8.400,6.200,12.700,16.300,"
        "340.200,291.400,512.700,680.900,1240.500,980.100,2100.300,2600.800,0\n";
    CHECK(strcmp(send("4,2\n"), expected) == 0);
    CHECK(g_take_reading_calls == 1);
    CHECK(strcmp(send("4,2\n"), expected) == 0); /* exact replay */
    CHECK(g_take_reading_calls == 1);            /* not re-consumed */
}

static void test_vibration_collision(void) {
    reset_session();
    handshake();
    proto_action_record(2, PROTO_CMD_RESET, PROTO_RESULT_OK, NULL, 0);
    CHECK(strcmp(send("4,2\n"), "4,2,1\n") == 0);
    CHECK(g_take_reading_calls == 0);
}

static void test_vibration_tx_failure(void) {
    reset_session();
    handshake();
    stub_set_tx_fail(true);
    CHECK(strcmp(send("4,2\n"), "") == 0);
    CHECK(g_take_reading_calls == 1); /* consumed and recorded */
    stub_set_tx_fail(false);
    const char *expected =
        "4,2,0,0,1,100,2.130,1.870,3.010,4.130,8.400,6.200,12.700,16.300,"
        "340.200,291.400,512.700,680.900,1240.500,980.100,2100.300,2600.800,0\n";
    CHECK(strcmp(send("4,2\n"), expected) == 0); /* replay, no re-consume */
    CHECK(g_take_reading_calls == 1);
}

static void test_vibration_serialization_failure(void) {
    reset_session();
    handshake();
    VibrationReading nan_r = { .valid = true, .rms_x = NAN };
    stub_set_vibration(true, true, nan_r);
    CHECK(strcmp(send("4,2\n"), "4,2,4\n") == 0); /* INTERNAL */
    CHECK(g_take_reading_calls == 1);
    CHECK(strcmp(send("4,2\n"), "4,2,4\n") == 0); /* replay INTERNAL */
    CHECK(g_take_reading_calls == 1);             /* not re-consumed */
}

/* ── RESET / BOOTLOADER ─────────────────────────────────────────── */

static void test_reset_acceptance_and_replay(void) {
    reset_session();
    handshake();
    CHECK(strcmp(send("17,2\n"), "17,2,0\n") == 0);
    CHECK(g_timer_create_calls == 1);
    CHECK(strcmp(send("17,2\n"), "17,2,0\n") == 0); /* replay */
    CHECK(g_timer_create_calls == 1);               /* not re-scheduled */
}

static void test_bootloader_acceptance(void) {
    reset_session();
    handshake();
    CHECK(strcmp(send("24,2\n"), "24,2,0\n") == 0);
    CHECK(g_timer_create_calls == 1);
}

static void test_reset_invalid_no_side_effect(void) {
    reset_session();
    handshake();
    CHECK(strcmp(send("17,2,3\n"), "17,2,1\n") == 0); /* wrong arity */
    CHECK(g_timer_create_calls == 0);
}

static void test_reset_collision(void) {
    reset_session();
    handshake();
    proto_action_record(2, PROTO_CMD_STATE_VIBRATION, PROTO_RESULT_OK, NULL, 0);
    CHECK(strcmp(send("17,2\n"), "17,2,1\n") == 0);
    CHECK(g_timer_create_calls == 0);
}

/* ── non-finite telemetry (AMB36) ───────────────────────────────── */

static void test_environment_nonfinite(void) {
    reset_session();
    handshake();
    EnvironmentReading e = { .ambient_c = NAN, .humidity_pct = 55.0f,
                             .dew_point_c = 9.31f, .valid = true };
    stub_set_environment(e, true);
    CHECK(strcmp(send("3,2\n"), "3,2,4\n") == 0); /* ambient non-finite → INTERNAL */

    reset_session();
    handshake();
    e = (EnvironmentReading){ .ambient_c = 18.42f, .humidity_pct = NAN,
                              .dew_point_c = 9.31f, .valid = true };
    stub_set_environment(e, true);
    CHECK(strcmp(send("3,2\n"), "3,2,4\n") == 0); /* humidity non-finite → INTERNAL */
}

static void test_orientation_nonfinite(void) {
    reset_session();
    handshake();
    OrientationReading o = { .pitch_deg = NAN, .roll_deg = 41.41f,
                             .ax_g = -0.353f, .ay_g = 0.661f, .az_g = 0.662f };
    stub_set_orientation(o);
    CHECK(strcmp(send("5,2\n"), "5,2,4\n") == 0); /* pitch non-finite → INTERNAL */
}

/* ── invalid ISO zone (AMB37) ───────────────────────────────────── */

static void test_vibration_invalid_iso_zone(void) {
    reset_session();
    handshake();
    VibrationReading r = { .valid = true, .iso_zone = 'X' };
    stub_set_vibration(true, true, r);
    CHECK(strcmp(send("4,2\n"), "4,2,4\n") == 0); /* INTERNAL */
    CHECK(g_take_reading_calls == 1);
    CHECK(strcmp(send("4,2\n"), "4,2,4\n") == 0); /* replay INTERNAL */
    CHECK(g_take_reading_calls == 1);             /* not re-consumed */
}

/* ── RESET / BOOTLOADER timer failures and deferred callbacks (AMB40) ── */

static void test_reset_timer_create_fail(void) {
    reset_session();
    handshake();
    stub_set_timer_create_fail(true);
    CHECK(strcmp(send("17,2\n"), "17,2,4\n") == 0); /* INTERNAL (create fail) */
    CHECK(g_timer_create_calls == 1);
    CHECK(strcmp(send("17,2\n"), "17,2,4\n") == 0); /* replay INTERNAL */
    CHECK(g_timer_create_calls == 1);               /* not re-executed */
}

static void test_reset_timer_start_fail(void) {
    reset_session();
    handshake();
    stub_set_timer_start_fail(true);
    CHECK(strcmp(send("17,2\n"), "17,2,4\n") == 0); /* INTERNAL (start fail) */
    CHECK(g_timer_delete_calls == 1);               /* timer released on failure */
}

static void test_reset_callback(void) {
    reset_session();
    handshake();
    CHECK(strcmp(send("17,2\n"), "17,2,0\n") == 0);
    CHECK(g_reset_calls == 0);   /* deferred, not yet rebooted */
    stub_fire_timer();
    CHECK(g_reset_calls == 1);   /* esp_restart invoked */
}

static void test_bootloader_callback(void) {
    reset_session();
    handshake();
    CHECK(strcmp(send("24,2\n"), "24,2,0\n") == 0);
    CHECK(g_prepare_download_calls == 0);
    CHECK(g_reset_calls == 0);
    CHECK(!g_force_download_boot_set);
    stub_fire_timer();
    CHECK(g_prepare_download_calls == 1); /* usb_cdc_prepare_download invoked */
    CHECK(g_force_download_boot_set);     /* then the force-download bit */
    CHECK(g_reset_calls == 1);            /* then esp_restart */
}

static void test_bootloader_prepare_failure(void) {
    reset_session();
    handshake();
    stub_set_prepare_download_fail(true);
    CHECK(strcmp(send("24,2\n"), "24,2,0\n") == 0); /* OK: accepted/scheduled */
    CHECK(g_reset_calls == 0);                       /* deferred, not yet rebooted */
    stub_fire_timer();
    CHECK(g_prepare_download_calls == 1);
    CHECK(!g_force_download_boot_set); /* no download mode on a failed prep */
    CHECK(g_reset_calls == 1);         /* reboots to restore USB */
    /* A same-id retry replays the cached OK; the deferred failure never changes
     * it and never re-executes the prepare. */
    stub_set_prepare_download_fail(false);
    CHECK(strcmp(send("24,2\n"), "24,2,0\n") == 0);
    CHECK(g_prepare_download_calls == 1);
    CHECK(g_timer_create_calls == 1);   /* not re-scheduled */
}

/* ── max-length cached payload replay (AMB31) ───────────────────── */

static void test_max_payload_replay(void) {
    reset_session();
    char payload[PROTO_MAX_LINE];
    memset(payload, 'x', sizeof(payload));
    proto_action_record(5, PROTO_CMD_STATE_VIBRATION, PROTO_RESULT_OK,
                        payload, sizeof(payload));
    handshake();
    stub_response_clear();
    proto_feed((const uint8_t *) "4,5\n", 4);  /* replay */
    const char *resp = stub_response_at(0);
    CHECK(strlen(resp) == 513);                /* 512 'x' + LF, no OOB read */
    for (int i = 0; i < 512; i++) {
        CHECK(resp[i] == 'x');
    }
    CHECK(resp[512] == '\n');
}

/* ── response count and order ───────────────────────────────────── */

static void test_response_order(void) {
    reset_session();
    const char *batch = "0,1,2\n2,2\n3,3\n";
    proto_feed((const uint8_t *) batch, strlen(batch));
    CHECK(stub_response_count() == 3);
    CHECK(strcmp(stub_response_at(0), "0,1,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(strcmp(stub_response_at(1), "2,2,0,0,0,0,3735928559\n") == 0);
    CHECK(strcmp(stub_response_at(2), "3,3,0,0,1,18.42,55.10,9.31\n") == 0);
}

/* ── fragmented / coalesced CSV input over the real feed path ─────── */

static void test_fragmented_input(void) {
    reset_session();
    stub_response_clear();
    /* A handshake split across several feeds is still one line. */
    proto_feed((const uint8_t *) "0,", 2);
    proto_feed((const uint8_t *) "1,", 2);
    proto_feed((const uint8_t *) "2\n", 2);
    CHECK(strcmp(stub_response(), "0,1,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(proto_session_handshake_done());
}

/* ── deferred DTR teardown / reconnect (AUD-01/AMB39, AMB41) ───────── */

static void test_teardown_drops_partial_line(void) {
    reset_session();
    handshake();
    /* A partial line, then disconnect+reconnect, then a fresh handshake: the
     * deferred reset is applied before the new bytes, so the partial line cannot
     * be completed from the new session's bytes. */
    stub_response_clear();
    proto_feed((const uint8_t *) "4,", 2);          /* partial STATE_VIBRATION */
    proto_request_session_reset();                   /* DTR deassert */
    proto_request_frame_reset();                     /* DTR assert */
    proto_service();                                 /* apply the deferred resets */
    const char *resp = send("0,2,2\n");
    CHECK(strcmp(resp, "0,2,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(proto_session_handshake_done());
}

static void test_disconnect_clears_cache(void) {
    reset_session();
    handshake();
    const char *expected =
        "4,2,0,0,1,100,2.130,1.870,3.010,4.130,8.400,6.200,12.700,16.300,"
        "340.200,291.400,512.700,680.900,1240.500,980.100,2100.300,2600.800,0\n";
    CHECK(strcmp(send("4,2\n"), expected) == 0);
    CHECK(g_take_reading_calls == 1);
    /* Disconnect + reconnect clears the cache and revokes authorization. */
    proto_request_session_reset();
    proto_request_frame_reset();
    proto_service();                                 /* apply the deferred resets */
    CHECK(strcmp(send("0,3,2\n"), "0,3,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(proto_session_handshake_done());
    /* The cleared cache means the same id re-executes (consumes again). */
    CHECK(strcmp(send("4,2\n"), expected) == 0);
    CHECK(g_take_reading_calls == 2);
}

static void test_disconnect_revokes_authorization(void) {
    reset_session();
    handshake();
    CHECK(proto_session_handshake_done());
    /* The deferred session reset is applied by proto_service before dispatch. */
    proto_request_session_reset();
    proto_service();
    CHECK(strcmp(send("2,2\n"), "2,2,2\n") == 0);   /* HANDSHAKE_REQUIRED */
    CHECK(!proto_session_handshake_done());
}

static void test_teardown_refuses_remaining_commands(void) {
    reset_session();
    handshake();
    /* The first command executes; a teardown lands before the next chunk, so the
     * remaining command from the terminated session must not execute, and its
     * response must not be transmitted. */
    stub_response_clear();
    proto_feed((const uint8_t *) "4,5\n", 4);        /* first command */
    CHECK(g_take_reading_calls == 1);
    proto_request_session_reset();                    /* DTR deassert */
    proto_feed((const uint8_t *) "17,6\n", 5);        /* remaining command */
    CHECK(g_timer_create_calls == 0);                 /* RESET did NOT execute */
    CHECK(stub_response_count() == 1);                /* only the first response */
}

static void test_reconnect_new_handshake(void) {
    reset_session();
    handshake();
    /* After a full teardown + service, a fresh handshake re-authorizes. */
    proto_request_session_reset();
    proto_request_frame_reset();
    proto_service();
    CHECK(!proto_session_handshake_done());
    CHECK(strcmp(send("0,7,2\n"), "0,7,0,2,1,amb,0.1.0,3735928559\n") == 0);
    CHECK(proto_session_handshake_done());
}

int main(void) {
    proto_session_init();

    test_handshake_compatible();
    test_handshake_incompatible();
    test_handshake_malformed();
    test_handshake_gate();
    test_handshake_revoke();
    test_handshake_malformed_id_revokes();
    test_handshake_collision();
    test_cache_survives_handshake_revoke();
    test_ring_record_and_replay();
    test_ring_immutable();
    test_ring_id_zero();
    test_ring_eviction();
    test_frame_bad_cr_correlation();
    test_malformed_unrecoverable();
    test_handshake_malformed_by_framing();
    test_reserved_id();
    test_unknown_command();
    test_timeout_uncorrelated();
    test_timeout_correlated();
    test_pending_cr_timeout();
    test_lone_cr_timeout();
    test_timeout_recovery();
    test_teardown_vs_invalidation();
    test_tx_failure();
    test_wire_contract();
    test_environment_sensor_absent();
    test_environment_sensor_fault();
    test_environment_dew_invalid();
    test_vibration_no_samples();
    test_vibration_sensor_absent();
    test_vibration_sensor_fault();
    test_vibration_single_execution();
    test_vibration_collision();
    test_vibration_tx_failure();
    test_vibration_serialization_failure();
    test_reset_acceptance_and_replay();
    test_bootloader_acceptance();
    test_reset_invalid_no_side_effect();
    test_reset_collision();
    test_environment_nonfinite();
    test_orientation_nonfinite();
    test_vibration_invalid_iso_zone();
    test_reset_timer_create_fail();
    test_reset_timer_start_fail();
    test_reset_callback();
    test_bootloader_callback();
    test_bootloader_prepare_failure();
    test_max_payload_replay();
    test_response_order();
    test_fragmented_input();
    test_teardown_drops_partial_line();
    test_disconnect_clears_cache();
    test_disconnect_revokes_authorization();
    test_teardown_refuses_remaining_commands();
    test_reconnect_new_handshake();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
