/* Proto — proto_action.c — RESET and BOOTLOADER.
 *
 * Both are recorded in the idempotency cache: a retried id replays the original
 * result instead of re-scheduling a second reboot timer.  RESET reboots the
 * firmware; BOOTLOADER reboots into the ROM download mode for button-less
 * flashing, reusing the existing usb_cdc_prepare_download() + force-download
 * procedure unchanged.  The reboot is scheduled ~200 ms out so the response is
 * flushed first.  A result of OK means the reboot was scheduled (accepted), not
 * that it completed.
 */
#include "proto_internal.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "usb_cdc.h"

#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"

static const char *TAG = "PROTO_ACTION";

/* Delayed reboot: the handler returns and the response is flushed before this. */
static void restart_timer_cb(void *arg) {
    (void) arg;
    esp_restart();
}

/* Delayed reboot into ROM download mode (button-less flashing). */
static void bootloader_timer_cb(void *arg) {
    (void) arg;
    if (usb_cdc_prepare_download() != ESP_OK) {
        /* Preparing the download PHY tears the OTG CDC down first, so a failure
         * here can leave the device without USB.  Reboot normally (without the
         * force-download bit) so the device comes back with a working CDC.  The
         * "accepted" response was already sent; a deferred failure never changes
         * it or the cached entry. */
        ESP_LOGE(TAG, "USB download preparation failed; rebooting to restore USB");
        esp_restart();
        return;
    }
    REG_SET_BIT(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    esp_restart();
}

/* Schedule `cb` 200 ms out.  Returns OK when scheduled, INTERNAL otherwise. */
static uint8_t schedule_reboot(esp_timer_cb_t cb, const char *name) {
    esp_timer_handle_t timer = NULL;
    esp_timer_create_args_t args = {
        .callback = cb,
        .name = name,
    };
    esp_err_t err = esp_timer_create(&args, &timer);
    if (err == ESP_OK) {
        err = esp_timer_start_once(timer, 200 * 1000);
        if (err != ESP_OK) {
            esp_timer_delete(timer);
        }
    }
    return (err == ESP_OK) ? PROTO_RESULT_OK : PROTO_RESULT_INTERNAL;
}

void proto_handle_reset(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_RESET, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }
    if (!proto_action_admit(PROTO_CMD_RESET, id)) {
        return;
    }
    uint8_t result = schedule_reboot(restart_timer_cb, "proto_reset");
    proto_action_record(id, PROTO_CMD_RESET, result, NULL, 0);
    proto_send_result(PROTO_CMD_RESET, id, result);
}

void proto_handle_bootloader(uint32_t id, const proto_csv_field_t *fields, int n) {
    (void) fields;
    if (n != 2) {
        proto_send_result(PROTO_CMD_BOOTLOADER, id, PROTO_RESULT_INVALID_REQUEST);
        return;
    }
    if (!proto_action_admit(PROTO_CMD_BOOTLOADER, id)) {
        return;
    }
    uint8_t result = schedule_reboot(bootloader_timer_cb, "proto_bootloader");
    proto_action_record(id, PROTO_CMD_BOOTLOADER, result, NULL, 0);
    proto_send_result(PROTO_CMD_BOOTLOADER, id, result);
}
