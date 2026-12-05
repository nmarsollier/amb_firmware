/* LED — led_beacon.c
 *
 * Purpose: beacon animation for the "sensor unreadable" state.
 *
 * Two quick green blinks, then a pause — like a lighthouse — so a faulty sensor
 * is obvious at a glance. Driven by a single one-shot esp_timer, created once in
 * led_beacon_init() and re-armed for every step.
 *
 * The timer lives for the whole program and is never deleted, so there is no
 * delete/leak lifecycle to manage: a failed re-arm simply stops the animation
 * and the persistent handle is re-armed by the next led_beacon_start().
 * led_beacon_stop() only stops it.  The handle, the running flag and the phase
 * are guarded by led_mutex, and the callback's whole body runs in one critical
 * section, so a stop can never race a tick on the handle.
 */
#include "led_internal.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "LED_BEACON";

/* blink -> blink -> pause -> repeat */
static const uint32_t s_beacon_hold_ms[] = { 200, 100, 200, 900 };
#define BEACON_STEP_COUNT (sizeof(s_beacon_hold_ms) / sizeof(s_beacon_hold_ms[0]))

/* Persistent timer handle: created once, re-armed for each step, never deleted. */
static esp_timer_handle_t s_beacon_timer;
static bool               s_beacon_running;
static unsigned int       s_beacon_phase;

static void beacon_tick(void *arg) {
    (void) arg;

    if (led_mutex == NULL || xSemaphoreTake(led_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (!s_beacon_running || s_beacon_timer == NULL) {
        /* Stopped (or never started) while this tick was queued. */
        xSemaphoreGive(led_mutex);
        return;
    }

    /* A stale tick — a previous animation's fire delayed past a stop/start — sees
     * the persistent timer already re-armed by the new animation.  Do nothing:
     * it must not re-arm an already scheduled timer, nor mistake that for a
     * re-arm failure. */
    if (esp_timer_is_active(s_beacon_timer)) {
        xSemaphoreGive(led_mutex);
        return;
    }

    bool on = (s_beacon_phase == 0 || s_beacon_phase == 2);
    uint32_t hold_ms = s_beacon_hold_ms[s_beacon_phase];
    s_beacon_phase = (s_beacon_phase + 1) % BEACON_STEP_COUNT;

    esp_err_t err = esp_timer_start_once(s_beacon_timer, (uint64_t) hold_ms * 1000UL);
    if (err == ESP_OK) {
        led_set_color_locked(on ? LED_ERROR_R : 0, on ? LED_ERROR_G : 0, on ? LED_ERROR_B : 0);
    } else {
        /* Cannot re-arm: stop the animation and fall back to a solid color so the
         * fault stays visible.  The persistent timer remains allocated and is
         * re-armed by the next led_beacon_start() — nothing is leaked. */
        ESP_LOGW(TAG, "beacon re-arm failed: %s", esp_err_to_name(err));
        s_beacon_running = false;
        led_set_color_locked(LED_ERROR_R, LED_ERROR_G, LED_ERROR_B);
    }

    xSemaphoreGive(led_mutex);
}

void led_beacon_init(void) {
    esp_timer_create_args_t args = {
        .callback = beacon_tick,
        .arg      = NULL,
        .name     = "led_beacon",
    };
    esp_err_t err = esp_timer_create(&args, &s_beacon_timer);
    if (err != ESP_OK) {
        s_beacon_timer = NULL;
        ESP_LOGE(TAG, "beacon timer create failed: %s", esp_err_to_name(err));
    }
}

void led_beacon_start(void) {
    if (led_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(led_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (s_beacon_running) {
        /* Already running — nothing to do. */
        xSemaphoreGive(led_mutex);
        return;
    }
    if (s_beacon_timer == NULL) {
        /* The timer could not be created — show a solid color so the fault is
         * still visible rather than leaving the LED in the previous state. */
        xSemaphoreGive(led_mutex);
        led_set_color(LED_ERROR_R, LED_ERROR_G, LED_ERROR_B);
        return;
    }

    s_beacon_phase = 0;
    s_beacon_running = true;
    xSemaphoreGive(led_mutex);

    /* Apply the first step immediately and schedule the next. */
    beacon_tick(NULL);
}

void led_beacon_stop(void) {
    if (led_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(led_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (s_beacon_running) {
        s_beacon_running = false;
        /* Best-effort cancel: the one-shot may already have fired, in which case
         * the tick observes !s_beacon_running and does not re-arm.  The persistent
         * timer is never deleted. */
        esp_timer_stop(s_beacon_timer);
    }
    xSemaphoreGive(led_mutex);
}
