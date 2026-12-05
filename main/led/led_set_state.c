/* LED — led_set_state.c
 *
 * Purpose: apply LED state transitions (green / red beacon).
 *
 * This is an internal helper called exclusively from led_update(). Other
 * modules must never call this directly — led_update() is the single public
 * entry point that decides the correct state.
 */
#include "led_internal.h"

#include "esp_err.h"
#include "esp_log.h"

/* ── Shared state ──────────────────────────────────────────── */

LedState led_current_state = LED_STATE_NORMAL;

static const char *TAG = "LED";

/* Persistent transmit buffer: rmt_transmit() may encode the data after the call
 * returns, so the buffer must outlive led_set_color() — a stack array would be
 * dead by then. */
static uint8_t s_rgb[3];

/* Set when a transmission did not finish within the wait window.  While set,
 * s_rgb may still be in use by RMT, so no further transmission is started until
 * the channel reports completion. */
static bool s_pending;

/* ── Internal API ──────────────────────────────────────────── */

/* Apply the color assuming led_mutex is already held.  Split out of
 * led_set_color() so the beacon tick can set the color and re-arm its timer in
 * one critical section, keeping the animation atomic with respect to
 * led_beacon_stop(). */
void led_set_color_locked(uint8_t r, uint8_t g, uint8_t b) {
    /* If the previous transmission is still pending, drop this update rather
     * than overwrite s_rgb while RMT is still reading it. */
    if (s_pending) {
        if (rmt_tx_wait_all_done(led_tx_chan, 0) != ESP_OK) {
            return;
        }
        s_pending = false;
    }

    s_rgb[0] = r;   /* LED byte order is RGB (this board's clone) */
    s_rgb[1] = g;
    s_rgb[2] = b;

    rmt_transmit_config_t tx_conf = { .loop_count = 0 };
    esp_err_t err = rmt_transmit(led_tx_chan, led_encoder, s_rgb, sizeof(s_rgb), &tx_conf);
    if (err == ESP_OK) {
        /* A WS2812 frame is ~30 µs, so 100 ms is effectively "until done". */
        err = rmt_tx_wait_all_done(led_tx_chan, 100);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "led wait incomplete: %s", esp_err_to_name(err));
            /* The transmission is still pending — protect s_rgb from reuse. */
            s_pending = true;
        }
    } else {
        ESP_LOGW(TAG, "rmt_transmit failed: %s", esp_err_to_name(err));
    }
}

void led_set_color(uint8_t r, uint8_t g, uint8_t b) {
    /* Never transmit unsynchronised: if the mutex failed to initialise there is
     * no way to guarantee s_rgb is not overwritten mid-transmission. */
    if (led_mutex == NULL) {
        return;
    }
    if (xSemaphoreTake(led_mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }

    led_set_color_locked(r, g, b);

    xSemaphoreGive(led_mutex);
}

void led_set_state(LedState state) {
    if (state == led_current_state) {
        return;
    }

    led_current_state = state;

    /* Stop the animation (if any) before applying the new state. */
    led_beacon_stop();

    switch (state) {
    case LED_STATE_NORMAL:
        led_set_color(LED_NORMAL_R, LED_NORMAL_G, LED_NORMAL_B);
        break;
    case LED_STATE_ERROR:
        led_beacon_start();
        break;
    }
}
