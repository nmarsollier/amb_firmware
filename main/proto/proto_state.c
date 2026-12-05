/* Proto — proto_state.c — STATE: coherent snapshots per target.
 *
 * Each STATE command reuses the existing sensor modules (environment,
 * vibration, sht31) for its measurements and health, and maps them onto the
 * stable wire enumerations (§6).  Sensor absence/fault and a non-finite dew
 * point are reported through the `error`/`valid`/`dew_valid` fields with finite
 * padding, never as a fabricated zero measurement.
 *
 * STATE_VIBRATION is read-and-reset and is the only STATE command recorded in
 * the idempotency cache (§7): its capture, serialization, record and transmit
 * are ordered so a retry replays the original response without re-consuming the
 * accumulators, and a serialization failure after consumption records INTERNAL.
 */
#include "proto_internal.h"

#include <math.h>

#include "esp_system.h"

#include "config.h"
#include "environment.h"
#include "vibration.h"

/* Wire enum mappings (§6). */

static int reset_reason_wire(void) {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return 0;
        case ESP_RST_SW:      return 1;
        case ESP_RST_PANIC:   return 2;
        case ESP_RST_BROWNOUT:return 3;
        case ESP_RST_WDT:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:return 4;
        case ESP_RST_USB:     return 5;
        default:              return 6;
    }
}

static int iso_zone_wire(char zone) {
    switch (zone) {
        case 'A': return 0;
        case 'B': return 1;
        case 'C': return 2;
        case 'D': return 3;
        default:  return -1;  /* invalid zone — rejected by the caller */
    }
}

/* ── 2 STATE_DEVICE ─────────────────────────────────────────────── */

void proto_handle_state_device(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_STATE_DEVICE, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    /* Current sensor health, not just boot-time presence: the LED uses the same
     * signals, so the protocol and the status LED can never disagree. */
    bool sensor_fault = !vibration_get_healthy() || !environment_ambient_valid();

    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_STATE_DEVICE,
                            (unsigned long) id, PROTO_RESULT_OK);
    proto_csv_put_enum(&w, sensor_fault ? 1 : 0);   /* health */
    proto_csv_put_enum(&w, sensor_fault ? 1 : 0);   /* sensor_health */
    proto_csv_put_enum(&w, reset_reason_wire());    /* reset_reason */
    proto_csv_put_u32(&w, proto_boot_id());         /* boot_id */
    proto_send_writer_checked(PROTO_CMD_STATE_DEVICE, id, &w);
}

/* ── 3 STATE_ENVIRONMENT ────────────────────────────────────────── */

void proto_handle_state_environment(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_STATE_ENVIRONMENT, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    EnvironmentReading e = environment_get_reading();

    int error;
    if (!e.present) {
        error = 1;  /* SENSOR_ABSENT */
    } else if (!e.valid) {
        error = 2;  /* SENSOR_FAULT */
    } else {
        error = 0;
    }
    /* The dew point can be non-finite (humidity <= 0); report it via dew_valid
     * rather than emitting nan/inf. */
    bool dew_valid = (error == 0) && isfinite(e.dew_point_c);

    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_STATE_ENVIRONMENT,
                            (unsigned long) id, PROTO_RESULT_OK);
    proto_csv_put_enum(&w, error);
    proto_csv_put_bool(&w, dew_valid);
    proto_csv_put_f32(&w, error == 0 ? e.ambient_c : 0.0f, 2);
    proto_csv_put_f32(&w, error == 0 ? e.humidity_pct : 0.0f, 2);
    proto_csv_put_f32(&w, dew_valid ? e.dew_point_c : 0.0f, 2);
    proto_send_writer_checked(PROTO_CMD_STATE_ENVIRONMENT, id, &w);
}

/* ── 4 STATE_VIBRATION (read-and-reset, idempotent) ─────────────── */

void proto_handle_state_vibration(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_STATE_VIBRATION, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    /* Admit check before any side effect: a retry replays the recorded response
     * and never re-consumes the accumulators. */
    if (!proto_action_admit(PROTO_CMD_STATE_VIBRATION, id)) {
        return;
    }

    /* One coherent snapshot of availability, health and the figures, captured
     * (and the accumulators reset) atomically — the side effect. */
    VibrationSnapshot snap;
    vibration_take_snapshot(&snap);

    int error;
    bool valid;
    if (!snap.enabled) {
        error = 1;  /* SENSOR_ABSENT (disabled) */
        valid = false;
    } else if (!snap.healthy) {
        error = 2;  /* SENSOR_FAULT (present but failing) */
        valid = false;
    } else if (!snap.reading.valid) {
        error = 0;  /* no samples accumulated since the previous read */
        valid = false;
    } else {
        error = 0;
        valid = true;
    }

    /* An invalid ISO zone on a valid reading is a serialization failure (§11),
     * never silently coerced to zone A.  The accumulators were already consumed,
     * so record INTERNAL for replay. */
    int iso = 0;
    if (valid) {
        iso = iso_zone_wire(snap.reading.iso_zone);
        if (iso < 0) {
            proto_action_record(id, PROTO_CMD_STATE_VIBRATION, PROTO_RESULT_INTERNAL,
                                NULL, 0);
            proto_send_result(PROTO_CMD_STATE_VIBRATION, id, PROTO_RESULT_INTERNAL);
            return;
        }
    }

    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_STATE_VIBRATION,
                            (unsigned long) id, PROTO_RESULT_OK);
    proto_csv_put_enum(&w, error);
    proto_csv_put_bool(&w, valid);
    if (valid) {
        proto_csv_put_u32(&w, VIB_SAMPLE_RATE_HZ);
        proto_csv_put_f32(&w, snap.reading.rms_x, 3);
        proto_csv_put_f32(&w, snap.reading.rms_y, 3);
        proto_csv_put_f32(&w, snap.reading.rms_z, 3);
        proto_csv_put_f32(&w, snap.reading.rms_total, 3);
        proto_csv_put_f32(&w, snap.reading.accel_peak_x, 3);
        proto_csv_put_f32(&w, snap.reading.accel_peak_y, 3);
        proto_csv_put_f32(&w, snap.reading.accel_peak_z, 3);
        proto_csv_put_f32(&w, snap.reading.accel_peak_total, 3);
        proto_csv_put_f32(&w, snap.reading.vel_rms_x, 3);
        proto_csv_put_f32(&w, snap.reading.vel_rms_y, 3);
        proto_csv_put_f32(&w, snap.reading.vel_rms_z, 3);
        proto_csv_put_f32(&w, snap.reading.vel_rms_total, 3);
        proto_csv_put_f32(&w, snap.reading.vel_peak_x, 3);
        proto_csv_put_f32(&w, snap.reading.vel_peak_y, 3);
        proto_csv_put_f32(&w, snap.reading.vel_peak_z, 3);
        proto_csv_put_f32(&w, snap.reading.vel_peak_total, 3);
        proto_csv_put_enum(&w, iso);
    } else {
        /* padding: sample_rate_hz=0, 16 floats 0.000, iso_zone=0 */
        proto_csv_put_u32(&w, 0);
        for (int i = 0; i < 16; i++) {
            proto_csv_put_f32(&w, 0.0f, 3);
        }
        proto_csv_put_enum(&w, 0);
    }

    /* Record before transmit (§7).  A serialization failure after the
     * accumulators were consumed records INTERNAL so a same-id retry replays it
     * instead of consuming another window. */
    if (w.overflow) {
        proto_action_record(id, PROTO_CMD_STATE_VIBRATION, PROTO_RESULT_INTERNAL,
                            NULL, 0);
        proto_send_result(PROTO_CMD_STATE_VIBRATION, id, PROTO_RESULT_INTERNAL);
    } else {
        proto_action_record(id, PROTO_CMD_STATE_VIBRATION, PROTO_RESULT_OK,
                            buf, (uint16_t) w.len);
        proto_send_writer(&w);
    }
}

/* ── 5 STATE_ORIENTATION ────────────────────────────────────────── */

void proto_handle_state_orientation(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_STATE_ORIENTATION, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }

    OrientationSnapshot snap;
    vibration_take_orientation_snapshot(&snap);

    int error;
    if (!snap.enabled) {
        error = 1;  /* SENSOR_ABSENT */
    } else if (!snap.healthy) {
        error = 2;  /* SENSOR_FAULT */
    } else {
        error = 0;
    }

    char buf[PROTO_RESPONSE_BUF_SIZE];
    proto_csv_writer_t w;
    proto_csv_writer_init(&w, buf, sizeof(buf));
    proto_csv_writer_append(&w, "%u,%lu,%u", PROTO_CMD_STATE_ORIENTATION,
                            (unsigned long) id, PROTO_RESULT_OK);
    proto_csv_put_enum(&w, error);
    proto_csv_put_f32(&w, error == 0 ? snap.orientation.pitch_deg : 0.0f, 2);
    proto_csv_put_f32(&w, error == 0 ? snap.orientation.roll_deg : 0.0f, 2);
    proto_csv_put_f32(&w, error == 0 ? snap.orientation.ax_g : 0.0f, 3);
    proto_csv_put_f32(&w, error == 0 ? snap.orientation.ay_g : 0.0f, 3);
    proto_csv_put_f32(&w, error == 0 ? snap.orientation.az_g : 0.0f, 3);
    proto_send_writer_checked(PROTO_CMD_STATE_ORIENTATION, id, &w);
}
