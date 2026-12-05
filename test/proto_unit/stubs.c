/*
 * Host stubs for the PROTO01 AMB dispatch test: the ESP/CDC primitives and the
 * sensor functions the proto layer depends on, plus response-capture helpers
 * the tests assert against.  No hardware.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "environment.h"
#include "vibration.h"
#include "sht31.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "usb_cdc.h"
#include "proto_line.h"

/* ── sensor state (controllable) ────────────────────────────────── */

static EnvironmentReading s_env;
static bool s_env_valid;
static bool s_sht31_present;
static VibrationReading s_vib;
static bool s_vib_enabled;
static bool s_vib_healthy;
static OrientationReading s_ori;
static esp_reset_reason_t s_reset_reason;

/* ── action counters / timer state ──────────────────────────────── */

int g_take_reading_calls;
int g_reset_calls;
int g_timer_create_calls;
int g_timer_delete_calls;
int g_prepare_download_calls;
bool g_force_download_boot_set;

static esp_timer_cb_t s_timer_cb;
static bool s_timer_create_fail;
static bool s_timer_start_fail;
static bool s_prepare_download_fail;

void stub_reset_sensors(void) {
    s_env = (EnvironmentReading){ .ambient_c = 18.42f, .humidity_pct = 55.10f,
                                  .dew_point_c = 9.31f, .valid = true };
    s_env_valid = true;
    s_sht31_present = true;
    s_vib = (VibrationReading){
        .valid = true,
        .rms_x = 2.13f, .rms_y = 1.87f, .rms_z = 3.01f, .rms_total = 4.13f,
        .accel_peak_x = 8.4f, .accel_peak_y = 6.2f, .accel_peak_z = 12.7f, .accel_peak_total = 16.3f,
        .vel_rms_x = 340.2f, .vel_rms_y = 291.4f, .vel_rms_z = 512.7f, .vel_rms_total = 680.9f,
        .vel_peak_x = 1240.5f, .vel_peak_y = 980.1f, .vel_peak_z = 2100.3f, .vel_peak_total = 2600.8f,
        .iso_zone = 'A',
    };
    s_vib_enabled = true;
    s_vib_healthy = true;
    s_ori = (OrientationReading){ .pitch_deg = -20.70f, .roll_deg = 41.41f,
                                  .ax_g = -0.353f, .ay_g = 0.661f, .az_g = 0.662f };
    s_reset_reason = ESP_RST_POWERON;

    g_take_reading_calls = 0;
    g_reset_calls = 0;
    g_timer_create_calls = 0;
    g_timer_delete_calls = 0;
    g_prepare_download_calls = 0;
    g_force_download_boot_set = false;
    s_timer_cb = NULL;
    s_timer_create_fail = false;
    s_timer_start_fail = false;
    s_prepare_download_fail = false;
}

void stub_set_sht31(bool present) {
    s_sht31_present = present;
}

void stub_set_environment(EnvironmentReading e, bool valid) {
    s_env = e;
    s_env_valid = valid;
}

void stub_set_vibration(bool enabled, bool healthy, VibrationReading r) {
    s_vib_enabled = enabled;
    s_vib_healthy = healthy;
    s_vib = r;
}

void stub_set_orientation(OrientationReading o) {
    s_ori = o;
}

void stub_set_reset_reason(esp_reset_reason_t r) {
    s_reset_reason = r;
}

void stub_set_timer_create_fail(bool fail) {
    s_timer_create_fail = fail;
}

void stub_set_timer_start_fail(bool fail) {
    s_timer_start_fail = fail;
}

void stub_set_prepare_download_fail(bool fail) {
    s_prepare_download_fail = fail;
}

/* Fire the most recently scheduled (deferred) reboot callback. */
void stub_fire_timer(void) {
    if (s_timer_cb != NULL) {
        s_timer_cb(NULL);
    }
}

/* ── sensor stubs ───────────────────────────────────────────────── */

bool sht31_is_present(void) {
    return s_sht31_present;
}

bool environment_ambient_valid(void) {
    return s_env_valid;
}

EnvironmentReading environment_get_reading(void) {
    EnvironmentReading r = s_env;
    r.present = s_sht31_present;
    r.valid = s_env_valid;
    return r;
}

bool vibration_get_healthy(void) {
    return s_vib_healthy;
}

void vibration_take_snapshot(VibrationSnapshot *out) {
    g_take_reading_calls++;
    if (out != NULL) {
        out->enabled = s_vib_enabled;
        out->healthy = s_vib_healthy;
        out->reading = s_vib;
    }
}

void vibration_take_orientation_snapshot(OrientationSnapshot *out) {
    if (out != NULL) {
        out->enabled = s_vib_enabled;
        out->healthy = s_vib_healthy;
        out->orientation = s_ori;
    }
}

/* ── ESP / CDC stubs ────────────────────────────────────────────── */

uint32_t esp_random(void) {
    return 0xDEADBEEFu;
}

esp_reset_reason_t esp_reset_reason(void) {
    return s_reset_reason;
}

void esp_restart(void) {
    g_reset_calls++;
}

int esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
    g_timer_create_calls++;
    if (s_timer_create_fail) {
        return 1;  /* non-ESP_OK */
    }
    s_timer_cb = (args != NULL) ? args->callback : NULL;
    if (out != NULL) {
        *out = (esp_timer_handle_t) 1;
    }
    return 0;
}

int esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us) {
    (void) timer;
    (void) timeout_us;
    return s_timer_start_fail ? 1 : 0;
}

int esp_timer_delete(esp_timer_handle_t timer) {
    (void) timer;
    g_timer_delete_calls++;
    return 0;
}

esp_err_t usb_cdc_prepare_download(void) {
    g_prepare_download_calls++;
    return s_prepare_download_fail ? ESP_FAIL : ESP_OK;
}

/* usb_cdc_send accumulates responses so the tests can assert count and order.
 * A `stub_set_tx_fail(true)` makes it report a physical TX failure without
 * capturing anything, so a lost-response path can be exercised. */
#define STUB_MAX_RESPONSES 64
static char s_responses[STUB_MAX_RESPONSES][PROTO_MAX_LINE + 2];
static int s_response_count;
static bool s_tx_fail;

bool usb_cdc_send(const uint8_t *data, size_t len) {
    (void) data;
    if (s_tx_fail) {
        return false;
    }
    if (len + 1 > sizeof(s_responses[0]) || s_response_count >= STUB_MAX_RESPONSES) {
        return false;
    }
    memcpy(s_responses[s_response_count], data, len);
    s_responses[s_response_count][len] = '\0';
    s_response_count++;
    return true;
}

void stub_set_tx_fail(bool fail) {
    s_tx_fail = fail;
}

const char *stub_response_at(int i) {
    return (i >= 0 && i < s_response_count) ? s_responses[i] : "";
}

const char *stub_response(void) {
    return s_response_count > 0 ? s_responses[s_response_count - 1] : "";
}

int stub_response_count(void) {
    return s_response_count;
}

void stub_response_clear(void) {
    s_response_count = 0;
}

static int64_t s_clock_us = 0;

int64_t esp_timer_get_time(void) {
    return s_clock_us;
}

void stub_set_time(int64_t us) {
    s_clock_us = us;
}
