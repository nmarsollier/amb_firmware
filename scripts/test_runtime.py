#!/usr/bin/env python3
"""Host regression tests of the production C runtime with fake I2C/USB/RTOS.
Run: python3 scripts/test_runtime.py (requires a C11 compiler).
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
COMMON = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_ERR_INVALID_RESPONSE 3
#define ESP_ERR_NOT_FOUND 4
#define ESP_ERR_TIMEOUT 5
#define ESP_ERR_INVALID_CRC 6
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
typedef unsigned TickType_t;
typedef int BaseType_t;
typedef void *SemaphoreHandle_t;
#define pdTRUE 1
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) ((ms) / 10)
static unsigned tick, delays, takes, gives;
static void (*delay_hook)(void);
static TickType_t xTaskGetTickCount(void) { return tick; }
static void vTaskDelay(TickType_t n) {
    assert(n > 0); tick += n; delays++; if (delay_hook) delay_hook();
}
static SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (void *)1; }
static int xSemaphoreTake(SemaphoreHandle_t m, unsigned timeout) {
    (void)timeout; assert(m); takes++; return pdTRUE;
}
static int xSemaphoreGive(SemaphoreHandle_t m) { assert(m); gives++; return pdTRUE; }
static int xTaskCreatePinnedToCore(void (*fn)(void *), const char *name,
        unsigned stack, void *arg, int priority, void *handle, int core) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)priority;
    (void)handle; (void)core; return pdPASS;
}
static int64_t now;
static int64_t esp_timer_get_time(void) { return now; }
#define GPIO_NUM_8 8
#define GPIO_NUM_9 9
#define GPIO_NUM_12 12
#define GPIO_NUM_13 13
#define GPIO_NUM_48 48
#define CONFIG_TINYUSB_CDC_TX_BUFSIZE 4096
#define TINYUSB_CDC_ACM_0 0
'''
VIBRATION = r'''
#include "vibration/vibration.c"
static esp_err_t boot_result, status_result, read_result, recovery_result;
static uint8_t fifo_count;
static unsigned recoveries;
static float sample_z = 1.0f;
static bool overrun_latched;
static esp_err_t overrun_read_result;
static int64_t drain_delay_us;
esp_err_t accelerometer_init(void) { return boot_result; }
esp_err_t accelerometer_recover(void) { recoveries++; return recovery_result; }
esp_err_t accelerometer_fifo_entries(uint8_t *n) { *n = fifo_count; return status_result; }
esp_err_t accelerometer_read_fifo(AccelSample *buf, size_t n) {
    for (size_t i = 0; i < n; i++) buf[i] = (AccelSample){0, 0, sample_z};
    overrun_latched = false;   /* reading DATA clears the Overrun flag (ADXL345) */
    now += drain_delay_us;     /* simulate a slow/preempted drain */
    return read_result;
}
esp_err_t accelerometer_fifo_overrun(bool *out) {
    if (out != NULL) *out = overrun_latched;
    return overrun_read_result;
}
static void poll_after(int64_t elapsed, uint8_t count) {
    now += elapsed; fifo_count = count; vibration_poll();
}
/* Read the accumulated figures through the retained snapshot API. */
static VibrationReading take_reading(void) {
    VibrationSnapshot snap;
    vibration_take_snapshot(&snap);
    return snap.reading;
}
static bool snapshot_enabled(void) {
    VibrationSnapshot snap;
    vibration_take_snapshot(&snap);
    return snap.enabled;
}
int main(void) {
    VibrationReading r;
    vibration_init();
    assert(!vibration_get_healthy());
    poll_after(10000, 2);
    assert(vibration_get_healthy());
    /* Fast empty polls after draining the FIFO are not sensor failures. */
    for (int i = 0; i < 10; i++) poll_after(1000, 0);
    assert(vibration_get_healthy() && recoveries == 0);
    /* Missing samples are a fault only after the elapsed-time deadline. */
    poll_after(250000, 0);
    assert(!vibration_get_healthy());
    r = take_reading(); assert(!r.valid);
    /* A recovered sample seeds the filters instead of creating a fake peak. */
    poll_after(10000, 2);
    r = take_reading(); assert(r.valid && r.rms_total == 0);
    /* Actual I2C failures count; empty-but-successful status resets the streak. */
    status_result = ESP_ERR_TIMEOUT;
    poll_after(10000, 0); assert(vibration_get_healthy());
    status_result = ESP_OK;
    poll_after(10000, 0); assert(vibration_get_healthy());
    status_result = ESP_ERR_TIMEOUT;
    poll_after(10000, 0); poll_after(10000, 0);
    assert(!vibration_get_healthy());
    recovery_result = ESP_ERR_TIMEOUT;
    poll_after(1000000, 0); assert(recoveries == 1);
    for (int i = 0; i < 20; i++) poll_after(10000, 0);
    assert(recoveries == 1); /* no retry storm */
    recovery_result = ESP_OK;
    poll_after(1000000, 0); assert(recoveries == 2);
    assert(!vibration_get_healthy()); /* configuration alone is not proof of life */
    status_result = ESP_OK;
    poll_after(10000, 2); assert(vibration_get_healthy());
    /* Boot-time absence also recovers without restarting the MCU. */
    boot_result = ESP_ERR_NOT_FOUND; vibration_init();
    assert(!snapshot_enabled());
    poll_after(1000000, 0); assert(snapshot_enabled());
    poll_after(10000, 2); assert(vibration_get_healthy());
    /* Partial FIFO reads cannot leak old statistics into the next interval. */
    read_result = ESP_ERR_TIMEOUT;
    poll_after(10000, 2); r = take_reading(); assert(!r.valid);
    read_result = ESP_OK;
    poll_after(10000, 2); r = take_reading();
    assert(r.valid && r.rms_total == 0);

    /* ── overrun (pre-drain flag) discards the compromised block ── */
    boot_result = ESP_OK; sample_z = 1.0f;
    vibration_init();
    poll_after(10000, 2);            /* accumulate {0,0,1} */
    overrun_latched = true;
    poll_after(10000, 3);            /* 3 samples + overrun -> discard */
    r = take_reading();
    assert(!r.valid);                /* the block was discarded, not integrated */
    assert(!overrun_latched);        /* the DATA read cleared the flag */
    /* The filter was reset: a step is absorbed (no transient). */
    sample_z = 2.0f;
    poll_after(10000, 2);
    r = take_reading();
    assert(r.valid && r.rms_total == 0.0f);
    sample_z = 1.0f;

    /* ── slow drain (during-drain) discards a multi-sample block ── */
    vibration_init();
    poll_after(10000, 2);
    drain_delay_us = 400000;         /* > occupancy-dependent bound */
    poll_after(10000, 3);            /* 3 samples + slow drain -> discard */
    drain_delay_us = 0;
    r = take_reading();
    assert(!r.valid);

    /* ── occupancy-dependent bound: 60 ms interruption, 28 pending ── */
    vibration_init();
    poll_after(10000, 2);
    drain_delay_us = 60000;          /* 60 ms: > 40 ms free-slot budget */
    poll_after(10000, 28);           /* 28 samples -> 4 free slots (40 ms) */
    drain_delay_us = 0;
    r = take_reading();
    assert(!r.valid);                /* detected via the occupancy-dependent bound */

    /* ── normal operation: a short drain integrates ── */
    vibration_init();
    poll_after(10000, 2);
    drain_delay_us = 5000;           /* 5 ms: within the bound */
    poll_after(10000, 4);
    drain_delay_us = 0;
    r = take_reading();
    assert(r.valid);                 /* integrated, not discarded */

    /* ── I2C failure reading INT_SOURCE is a fault, not "no overrun" ── */
    vibration_init();
    poll_after(10000, 2);
    overrun_read_result = ESP_ERR_TIMEOUT;
    poll_after(10000, 2);            /* overrun read fails -> consec=1 */
    poll_after(10000, 2);            /* consec=2 -> fault */
    assert(!vibration_get_healthy());
    overrun_read_result = ESP_OK;

    /* ── coherent snapshot ── */
    vibration_init();
    poll_after(10000, 2);
    VibrationSnapshot snap;
    vibration_take_snapshot(&snap);
    assert(snap.enabled && snap.healthy && snap.reading.valid);

    /* ── orientation is not healthy immediately after a discard (AUD-26) ── */
    vibration_init();
    poll_after(10000, 2);            /* establish a trustworthy orientation */
    { OrientationSnapshot o; vibration_take_orientation_snapshot(&o);
      assert(o.healthy); }
    overrun_latched = true;
    poll_after(10000, 2);            /* discard -> s_first_sample re-armed */
    { OrientationSnapshot o; vibration_take_orientation_snapshot(&o);
      assert(!o.healthy); }          /* stale orientation not published */
    poll_after(10000, 2);            /* a trustworthy sample reinitialises */
    { OrientationSnapshot o; vibration_take_orientation_snapshot(&o);
      assert(o.healthy); }

    puts("vibration: empty FIFO, stale data, I2C faults, retry limits, recovery, overrun, drain, occupancy, orientation, snapshot passed");
}
'''
USB = r'''
static bool connected = true;
static unsigned available, queue_calls, clears, short_write;
static size_t last_len;
static bool tud_cdc_n_connected(int itf) { (void)itf; return connected; }
static unsigned tud_cdc_n_write_available(int itf) { (void)itf; return available; }
static bool tud_cdc_n_write_clear(int itf) { (void)itf; clears++; available = 4096; return true; }
static size_t tinyusb_cdcacm_write_queue(int itf, const uint8_t *data, size_t len) {
    (void)itf; (void)data; assert(available >= len);
    queue_calls++; last_len = len; available -= len;
    return short_write ? len - 1 : len;
}
static esp_err_t tinyusb_cdcacm_write_flush(int itf, unsigned timeout) {
    (void)itf; (void)timeout; return ESP_OK;
}
#include "usb_cdc/usb_cdc_tx.c"
SemaphoreHandle_t usb_cdc_rx_sem = (void *)1;
SemaphoreHandle_t usb_cdc_tx_mutex = (void *)2;
static void reconnect(void) { usb_cdc_tx_reset(); delay_hook = NULL; }
static void drain(void) { available = 4096; delay_hook = NULL; }
int main(void) {
    uint8_t frame[2052] = {0};
    /* A full FIFO times out with no partial frame and without poisoning TX. */
    assert(!usb_cdc_send(frame, sizeof(frame)));
    assert(tick == 100 && delays == 100 && queue_calls == 0);
    available = 4096;
    assert(usb_cdc_send(frame, sizeof(frame)) && last_len == 2052);
    /* Insufficient space waits for the whole frame, including its prefix. */
    available = 2051; delay_hook = drain;
    assert(usb_cdc_send(frame, sizeof(frame)));
    /* Reconnect callback never takes the TX lock, even during a blocked send. */
    unsigned before = takes;
    usb_cdc_tx_reset(); assert(takes == before);
    assert(!usb_cdc_send(frame, sizeof(frame)));
    usb_cdc_tx_service(); assert(clears == 1);
    assert(usb_cdc_send(frame, sizeof(frame)));
    available = 0; delay_hook = reconnect;
    assert(!usb_cdc_send(frame, sizeof(frame)));
    usb_cdc_tx_service(); assert(clears == 2);
    assert(usb_cdc_send(frame, sizeof(frame)));
    /* Disconnect/oversize writes are rejected without queueing bytes. */
    before = queue_calls; connected = false;
    assert(!usb_cdc_send(frame, sizeof(frame)) && queue_calls == before);
    connected = true;
    assert(!usb_cdc_send(frame, 4097) && queue_calls == before);
    /* Defensive handling if the underlying driver violates the reservation. */
    available = 4096; short_write = 1;
    assert(!usb_cdc_send(frame, sizeof(frame)));
    short_write = 0; available = 4096;
    assert(!usb_cdc_send(frame, sizeof(frame)));
    usb_cdc_tx_reset(); usb_cdc_tx_service();
    assert(usb_cdc_send(frame, sizeof(frame)));
    puts("USB: bounded timeout, whole frames, retry without reconnect, deferred reset passed");
}
'''

DRIVER = r'''
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef int i2c_port_t;
typedef int gpio_num_t;
#define I2C_NUM_1 1
#define I2C_ADDR_BIT_LEN_7 7
typedef struct { int dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
static uint8_t registers[256] = {[0] = 0xe5};
static unsigned buses, devices, resets, writes;
static esp_err_t probe_result, reset_result, attach_result;
static int corrupt_register = -1;
static esp_err_t i2c_master_transmit_receive(void *dev, const uint8_t *reg,
        size_t tx_len, uint8_t *out, size_t rx_len, int timeout) {
    assert(dev); (void)tx_len; (void)timeout;
    for (size_t i = 0; i < rx_len; i++) out[i] = registers[*reg + i];
    if (*reg == corrupt_register) *out ^= 1;
    return ESP_OK;
}
static esp_err_t i2c_master_transmit(void *dev, const uint8_t *data, size_t len, int timeout) {
    assert(dev && len == 2); (void)timeout;
    registers[data[0]] = data[1]; writes++; return ESP_OK;
}
static esp_err_t i2c_master_bus_add_device(void *bus, const i2c_device_config_t *cfg, void **dev) {
    assert(bus); (void)cfg;
    if (attach_result != ESP_OK) return attach_result;
    *dev = (void *)2; devices++; return ESP_OK;
}
static esp_err_t i2c_master_probe(void *bus, unsigned addr, int timeout) {
    assert(bus); (void)addr; (void)timeout; return probe_result;
}
static esp_err_t i2c_master_bus_reset(void *bus) { assert(bus); resets++; return reset_result; }
#include "accelerometer/accelerometer_init.c"
#include "accelerometer/accelerometer_fifo.c"
esp_err_t i2c_bus_create(i2c_port_t port, gpio_num_t sda, gpio_num_t scl, void **bus) {
    (void)port; (void)sda; (void)scl; buses++; *bus = (void *)1; return ESP_OK;
}
int main(void) {
    /* Device allocation can be retried without allocating another bus. */
    attach_result = ESP_ERR_TIMEOUT;
    assert(accelerometer_init() == ESP_ERR_TIMEOUT && buses == 1);
    attach_result = ESP_OK; probe_result = ESP_ERR_NOT_FOUND;
    assert(accelerometer_recover() == ESP_ERR_NOT_FOUND);
    assert(buses == 1 && devices == 1);
    AccelSample sample;
    uint8_t count;
    assert(accelerometer_fifo_entries(&count) == ESP_ERR_INVALID_STATE);
    assert(accelerometer_read_fifo(&sample, 1) == ESP_ERR_INVALID_STATE);
    /* Recovery restores lost configuration on the existing device/bus. */
    probe_result = ESP_OK;
    assert(accelerometer_recover() == ESP_OK);
    assert(registers[0x2d] == 8);
    assert(registers[0x38] == 0x80 && registers[0x2c] == 0x0a);
    registers[0x2d] = 0; registers[0x38] = 0;
    assert(accelerometer_recover() == ESP_OK);
    assert(registers[0x2d] == 8 && registers[0x38] == 0x80);
    assert(buses == 1 && devices == 1 && resets == 2);
    /* Failed reset or mismatched configuration must not declare recovery. */
    unsigned before = writes;
    reset_result = ESP_ERR_TIMEOUT;
    assert(accelerometer_recover() == ESP_ERR_TIMEOUT && writes == before);
    reset_result = ESP_OK; corrupt_register = 0x2c;
    assert(accelerometer_recover() == ESP_ERR_INVALID_STATE);
    /* A failed recovery must not declare the sensor present: the retained FIFO
     * API refuses to read (AUD-19 restored assertion). */
    assert(accelerometer_fifo_entries(&count) == ESP_ERR_INVALID_STATE);
    corrupt_register = -1;
    assert(accelerometer_recover() == ESP_OK);
    assert(buses == 1 && devices == 1);
    /* Overrun flag: INT_SOURCE's Overrun bit is reported.  Clearing is a DATA
     * register read (not emulated here). */
    bool overrun = false;
    assert(accelerometer_fifo_overrun(&overrun) == ESP_OK && !overrun);
    registers[0x30] = 0x01;
    assert(accelerometer_fifo_overrun(&overrun) == ESP_OK && overrun);
    registers[0x30] = 0x00;
    assert(accelerometer_fifo_overrun(&overrun) == ESP_OK && !overrun);
    puts("ADXL345: allocation retry, bus reset, register restoration, overrun and verification passed");
}
'''

SHT31 = r'''
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef int i2c_port_t;
typedef int gpio_num_t;
#define I2C_NUM_0 0
#define I2C_ADDR_BIT_LEN_7 7
typedef struct { int dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
static unsigned buses, devices, resets;
static esp_err_t probe_result, reset_result, attach_result;
/* Return a 25.00 C / 50.00 % SHT31 measurement with valid CRCs. */
static esp_err_t i2c_master_transmit_receive(void *dev, const uint8_t *cmd,
        size_t tx_len, uint8_t *out, size_t rx_len, int timeout) {
    (void)dev; (void)cmd; (void)tx_len; (void)timeout;
    static const uint8_t data[6] = { 0x66, 0x66, 0x93, 0x7F, 0xFF, 0x8F };
    for (size_t i = 0; i < rx_len && i < sizeof(data); i++) out[i] = data[i];
    return ESP_OK;
}
static esp_err_t i2c_master_bus_add_device(void *bus, const i2c_device_config_t *cfg, void **dev) {
    (void)bus; (void)cfg;
    if (attach_result != ESP_OK) return attach_result;
    *dev = (void *)2; devices++; return ESP_OK;
}
static esp_err_t i2c_master_probe(void *bus, unsigned addr, int timeout) {
    (void)bus; (void)addr; (void)timeout; return probe_result;
}
static esp_err_t i2c_master_bus_reset(void *bus) { (void)bus; resets++; return reset_result; }
#include "sht31/sht31_init.c"
#include "sht31/sht31_read.c"
esp_err_t i2c_bus_create(i2c_port_t port, gpio_num_t sda, gpio_num_t scl, void **bus) {
    (void)port; (void)sda; (void)scl; buses++; *bus = (void *)1; return ESP_OK;
}
int main(void) {
    /* Device attach can fail without creating another bus (AUD-05). */
    attach_result = ESP_ERR_TIMEOUT;
    assert(sht31_init() == ESP_ERR_TIMEOUT && buses == 1 && devices == 0);
    /* Recovery reuses the bus and re-attaches the device. */
    attach_result = ESP_OK; probe_result = ESP_ERR_NOT_FOUND;
    assert(sht31_recover() == ESP_ERR_NOT_FOUND);
    assert(buses == 1 && devices == 1);
    /* Recovery restores presence on the existing bus/device. */
    probe_result = ESP_OK;
    assert(sht31_recover() == ESP_OK && sht31_is_present());
    assert(buses == 1 && devices == 1 && resets == 1);
    /* A failed bus reset must not declare recovery. */
    reset_result = ESP_ERR_TIMEOUT;
    assert(sht31_recover() == ESP_ERR_TIMEOUT && !sht31_is_present());
    puts("SHT31: partial init, handle reuse, reset and recovery passed");
}
'''

ENVIRONMENT = r'''
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;
typedef int i2c_port_t;
typedef int gpio_num_t;
#define I2C_NUM_0 0
#define I2C_ADDR_BIT_LEN_7 7
typedef struct { int dev_addr_length, device_address, scl_speed_hz; } i2c_device_config_t;
static unsigned buses, devices, resets;
static esp_err_t probe_result = ESP_OK;
static esp_err_t read_result = ESP_OK;
static esp_err_t i2c_master_transmit_receive(void *dev, const uint8_t *cmd,
        size_t tx_len, uint8_t *out, size_t rx_len, int timeout) {
    (void)dev; (void)cmd; (void)tx_len; (void)timeout;
    if (read_result != ESP_OK) return read_result;
    static const uint8_t data[6] = { 0x66, 0x66, 0x93, 0x7F, 0xFF, 0x8F };
    for (size_t i = 0; i < rx_len && i < sizeof(data); i++) out[i] = data[i];
    return ESP_OK;
}
static esp_err_t i2c_master_bus_add_device(void *bus, const i2c_device_config_t *cfg, void **dev) {
    (void)bus; (void)cfg; *dev = (void *)2; devices++; return ESP_OK;
}
static esp_err_t i2c_master_probe(void *bus, unsigned addr, int timeout) {
    (void)bus; (void)addr; (void)timeout; return probe_result;
}
static esp_err_t i2c_master_bus_reset(void *bus) { (void)bus; resets++; return ESP_OK; }
#define TAG sht31_tag
#include "sht31/sht31_init.c"
#include "sht31/sht31_read.c"
#undef TAG
#define TAG env_tag
#include "environment/environment.c"
#undef TAG
esp_err_t i2c_bus_create(i2c_port_t port, gpio_num_t sda, gpio_num_t scl, void **bus) {
    (void)port; (void)sda; (void)scl; buses++; *bus = (void *)1; return ESP_OK;
}
int main(void) {
    /* Sensor absent at boot: no valid reading, no recovery within the first second. */
    probe_result = ESP_ERR_NOT_FOUND;
    environment_init();
    assert(!sht31_is_present());
    assert(!environment_ambient_valid());
    assert(resets == 0);

    /* Recovery without reboot after the interval elapses. */
    probe_result = ESP_OK;
    now += 1000000;
    environment_update();
    assert(sht31_is_present());
    assert(environment_ambient_valid());
    { EnvironmentReading r = environment_get_reading();
      assert(r.present && r.valid && r.ambient_c > 24.0f && r.ambient_c < 26.0f); }

    /* Transient read failure: one bad cycle, recovers without a bus reset. */
    unsigned before = resets;
    read_result = ESP_ERR_TIMEOUT;
    environment_update();
    assert(!environment_ambient_valid());
    read_result = ESP_OK;
    environment_update();
    assert(environment_ambient_valid());
    assert(resets == before);

    /* Probe succeeds but reads keep failing: no valid measurement, no premature
     * recovery (AUD-13). */
    read_result = ESP_ERR_TIMEOUT;
    now += 1000000; environment_update();  /* consec=1 */
    now += 1000000; environment_update();  /* consec=2 -> recovery, probe OK, read fails */
    assert(sht31_is_present());            /* probe succeeded */
    assert(!environment_ambient_valid());  /* but no valid measurement */
    { EnvironmentReading r = environment_get_reading();
      assert(r.present && !r.valid); }     /* coherent snapshot: present but invalid */
    read_result = ESP_OK;                  /* the read recovers next */
    environment_update();
    assert(environment_ambient_valid());

    /* Sensor disappears again and stays absent: recovery is bounded. */
    read_result = ESP_ERR_TIMEOUT;
    probe_result = ESP_ERR_NOT_FOUND;
    now += 1000000; environment_update();
    now += 1000000; environment_update();
    assert(!sht31_is_present());
    before = resets;
    for (int i = 0; i < 3; i++) {
        now += 1000000;
        environment_update();
    }
    assert(resets == before + 3);  /* one reset per second, no storm */
    environment_update();          /* same second: no extra reset */
    assert(resets == before + 3);
    assert(!environment_ambient_valid());
    { EnvironmentReading r = environment_get_reading();
      assert(!r.present && !r.valid); }    /* coherent snapshot: absent and invalid */

    puts("environment: absence, recovery, transient/persistent failure, bounded retries passed");
}
'''

LED = r'''
typedef void *rmt_channel_handle_t;
typedef void *rmt_encoder_handle_t;
typedef struct { int loop_count; } rmt_transmit_config_t;

static unsigned rmt_transmit_calls;
static int rmt_transmit_result;
static int rmt_wait_result;
static uint8_t last_rgb[3];

static int rmt_transmit(rmt_channel_handle_t chan, rmt_encoder_handle_t enc,
                        const void *data, size_t len, const rmt_transmit_config_t *cfg) {
    (void) chan; (void) enc; (void) cfg;
    rmt_transmit_calls++;
    if (len == 3) {
        last_rgb[0] = ((const uint8_t *) data)[0];
        last_rgb[1] = ((const uint8_t *) data)[1];
        last_rgb[2] = ((const uint8_t *) data)[2];
    }
    return rmt_transmit_result;
}
static int rmt_tx_wait_all_done(rmt_channel_handle_t chan, int timeout) {
    (void) chan; (void) timeout;
    return rmt_wait_result;
}

typedef void (*esp_timer_cb_t)(void *arg);
typedef struct esp_timer *esp_timer_handle_t;
typedef struct {
    esp_timer_cb_t callback;
    void *arg;
    const char *name;
} esp_timer_create_args_t;

static esp_timer_cb_t s_timer_cb;
static bool s_timer_active;              /* models the armed/active state */
static int create_result, start_once_result;
static int create_calls, start_calls, stop_calls, delete_calls;
static uint64_t last_timeout_us;

static int esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
    create_calls++;
    s_timer_cb = args->callback;
    s_timer_active = false;
    if (create_result == 0) {
        *out = (esp_timer_handle_t) 1;
    } else {
        *out = NULL;
    }
    return create_result;
}
static int esp_timer_is_active(esp_timer_handle_t timer) {
    (void) timer;
    return s_timer_active ? 1 : 0;
}
static int esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us) {
    (void) timer;
    start_calls++;
    last_timeout_us = timeout_us;
    if (start_once_result != 0) {
        return start_once_result;
    }
    if (s_timer_active) {
        return 1;   /* ESP_ERR_INVALID_STATE: already armed */
    }
    s_timer_active = true;
    return 0;
}
static int esp_timer_stop(esp_timer_handle_t timer) {
    (void) timer;
    stop_calls++;
    s_timer_active = false;
    return 0;
}
static int esp_timer_delete(esp_timer_handle_t timer) {
    (void) timer;
    delete_calls++;
    return 0;
}

/* Simulate the one-shot firing: it becomes inactive, then the callback runs. */
static void fire_timer(void) {
    s_timer_active = false;
    s_timer_cb(NULL);
}

rmt_channel_handle_t led_tx_chan = (rmt_channel_handle_t) 1;
rmt_encoder_handle_t led_encoder = (rmt_encoder_handle_t) 2;
SemaphoreHandle_t led_mutex;

#define TAG led_beacon_tag
#include "led/led_beacon.c"
#undef TAG
#define TAG led_set_state_tag
#include "led/led_set_state.c"
#undef TAG

int main(void) {
    led_mutex = xSemaphoreCreateMutex();
    assert(led_mutex != NULL);
    rmt_transmit_result = 0;
    rmt_wait_result = 0;

    /* ── timer creation failure: solid fallback, no crash, nothing armed ── */
    create_result = 1;
    led_beacon_init();
    assert(create_calls == 1);
    led_beacon_start();
    assert(start_calls == 0);              /* no tick, no re-arm */
    assert(rmt_transmit_calls >= 1);
    assert(last_rgb[0] == 0 && last_rgb[1] == 64 && last_rgb[2] == 0);
    led_beacon_stop();
    assert(delete_calls == 0);             /* persistent timer never deleted */

    /* ── normal animation: color + hold-time sequence, then a clean stop ── */
    create_result = 0;
    start_once_result = 0;
    create_calls = start_calls = stop_calls = delete_calls = 0;
    rmt_transmit_calls = 0;
    led_beacon_init();                     /* create the persistent timer */
    assert(create_calls == 1);
    led_beacon_start();
    assert(start_calls == 1);
    assert(last_timeout_us == 200000);     /* phase 0: on, 200 ms */
    assert(last_rgb[0] == 0 && last_rgb[1] == 64 && last_rgb[2] == 0);
    fire_timer();
    assert(last_timeout_us == 100000 && last_rgb[1] == 0);   /* phase 1: off */
    fire_timer();
    assert(last_timeout_us == 200000 && last_rgb[1] == 64);  /* phase 2: on */
    fire_timer();
    assert(last_timeout_us == 900000 && last_rgb[1] == 0);   /* phase 3: off */

    led_beacon_stop();
    assert(stop_calls == 1);
    assert(delete_calls == 0);             /* persistent timer never deleted */

    /* A stale tick (queued before the stop) must not re-arm or set color. */
    int before_start = start_calls;
    unsigned before_tx = rmt_transmit_calls;
    s_timer_cb(NULL);
    assert(start_calls == before_start);
    assert(rmt_transmit_calls == before_tx);

    /* Restart after stop: a fresh animation reusing the same persistent timer. */
    led_beacon_start();
    assert(create_calls == 1);             /* no new timer allocated */
    assert(start_calls == before_start + 1);
    assert(last_timeout_us == 200000);     /* phase reset to 0 */
    led_beacon_stop();

    /* ── initial scheduling failure inside the tick: solid fallback, no leak ── */
    start_once_result = 1;
    create_calls = start_calls = stop_calls = delete_calls = 0;
    rmt_transmit_calls = 0;
    led_beacon_start();
    assert(start_calls == 1);
    assert(rmt_transmit_calls >= 1);
    assert(last_rgb[0] == 0 && last_rgb[1] == 64 && last_rgb[2] == 0); /* solid */
    assert(delete_calls == 0);             /* timer retained, not leaked */

    /* Recovery after a failed re-arm: the same persistent timer is re-armed. */
    start_once_result = 0;
    led_beacon_start();
    assert(create_calls == 0);             /* still no new timer */
    assert(start_calls == 2);
    assert(last_timeout_us == 200000);
    led_beacon_stop();

    /* ── later re-arm failure: a running animation fails on a later step ── */
    start_once_result = 0;
    led_beacon_start();                     /* resume: first tick re-arms OK */
    assert(start_calls == 3);
    assert(last_timeout_us == 200000);
    start_once_result = 1;
    int before_start2 = start_calls;
    unsigned before_tx2 = rmt_transmit_calls;
    fire_timer();                           /* a later step fails to re-arm */
    assert(start_calls == before_start2 + 1);
    assert(rmt_transmit_calls == before_tx2 + 1);
    assert(last_rgb[0] == 0 && last_rgb[1] == 64 && last_rgb[2] == 0); /* solid */
    assert(delete_calls == 0);              /* still retained */
    assert(create_calls == 0);              /* still the same timer */
    led_beacon_stop();                      /* clean stopped state */

    /* ── stale callback: stop → restart → old callback (AUD-29) ── */
    start_once_result = 0;
    create_calls = start_calls = stop_calls = delete_calls = 0;
    rmt_transmit_calls = 0;
    led_beacon_start();                     /* animation A: first tick re-arms */
    assert(start_calls == 1 && s_timer_active);
    led_beacon_stop();                      /* stop A */
    assert(!s_timer_active);
    led_beacon_start();                     /* restart B: first tick re-arms */
    assert(start_calls == 2 && s_timer_active);
    int before_start3 = start_calls;
    unsigned before_tx3 = rmt_transmit_calls;
    s_timer_cb(NULL);                       /* A's old callback runs now (stale) */
    assert(start_calls == before_start3);   /* no re-arm of the scheduled timer */
    assert(rmt_transmit_calls == before_tx3); /* no color change */
    assert(s_timer_active);                 /* B's animation still armed */
    /* The new animation continues normally on its next fire. */
    fire_timer();
    assert(last_timeout_us == 100000 && last_rgb[1] == 0);  /* phase 1: off */
    led_beacon_stop();

    /* ── repeated start/stop never accumulates timer resources ── */
    start_once_result = 0;
    create_calls = delete_calls = 0;
    for (int i = 0; i < 8; i++) {
        led_beacon_start();
        led_beacon_stop();
    }
    assert(create_calls == 0);             /* no new timer created */
    assert(delete_calls == 0);             /* nothing deleted (persistent) */

    puts("LED: create failure, normal pattern, stop/callback lifecycle, re-arm failure, stale callback, no leak passed");
}
'''

I2CBUS = r'''
typedef int i2c_port_t;
typedef int gpio_num_t;
typedef int i2c_clock_source_t;
typedef void *i2c_master_bus_handle_t;
#define I2C_NUM_MAX 2
#define I2C_CLK_SRC_DEFAULT 0
typedef struct {
    i2c_port_t i2c_port;
    gpio_num_t sda_io_num;
    gpio_num_t scl_io_num;
    i2c_clock_source_t clk_source;
    int glitch_ignore_cnt;
    struct { int enable_internal_pullup; } flags;
} i2c_master_bus_config_t;

static unsigned new_bus_calls;
static esp_err_t bus_create_result;
static esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *out) {
    (void) cfg;
    new_bus_calls++;
    if (bus_create_result != ESP_OK) return bus_create_result;
    *out = (i2c_master_bus_handle_t) 1;
    return ESP_OK;
}

/* Count the error logs so the once-per-port diagnostic can be asserted. */
#undef ESP_LOGE
static int log_error_calls;
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), (void)(fmt), log_error_calls++)

#include "i2c_bus/i2c_bus.c"

int main(void) {
    i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t) 7;

    /* A failure on port 0 logs once, then is silent on retry. */
    bus_create_result = ESP_ERR_NOT_FOUND;
    assert(i2c_bus_create((i2c_port_t)0, (gpio_num_t)8, (gpio_num_t)9, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 1 && bus == NULL);
    assert(i2c_bus_create((i2c_port_t)0, (gpio_num_t)8, (gpio_num_t)9, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 1);   /* still once */

    /* Port 1 is independent: it logs even though port 0 already failed. */
    assert(i2c_bus_create((i2c_port_t)1, (gpio_num_t)12, (gpio_num_t)13, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 2);
    assert(i2c_bus_create((i2c_port_t)1, (gpio_num_t)12, (gpio_num_t)13, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 2);   /* still once for port 1 */

    /* Success clears the flag, so a later failure on the same port logs again. */
    bus_create_result = ESP_OK;
    assert(i2c_bus_create((i2c_port_t)0, (gpio_num_t)8, (gpio_num_t)9, &bus) == ESP_OK && bus != NULL);
    bus_create_result = ESP_ERR_NOT_FOUND;
    assert(i2c_bus_create((i2c_port_t)0, (gpio_num_t)8, (gpio_num_t)9, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 3);   /* a new episode re-logged */

    /* An invalid port (I2C_NUM_MAX) is not indexed: no out-of-bounds diagnostic
     * state access, no crash, and no log even when creation fails. */
    bus_create_result = ESP_ERR_NOT_FOUND;
    assert(i2c_bus_create((i2c_port_t)I2C_NUM_MAX, (gpio_num_t)8, (gpio_num_t)9, &bus) == ESP_ERR_NOT_FOUND);
    assert(log_error_calls == 3);

    /* NULL out_bus is rejected before any bus work. */
    assert(i2c_bus_create((i2c_port_t)0, (gpio_num_t)8, (gpio_num_t)9, NULL) == ESP_ERR_INVALID_ARG);

    puts("I2C_BUS: per-port once-only failure log, independence, bounds check passed");
}
'''

def main():
    with tempfile.TemporaryDirectory(prefix='amb-runtime-') as directory:
        tmp = Path(directory)
        for header in ('esp_err.h', 'esp_log.h', 'esp_timer.h', 'sdkconfig.h',
                       'freertos/FreeRTOS.h', 'freertos/semphr.h', 'freertos/task.h',
                       'driver/gpio.h', 'driver/i2c_master.h', 'driver/rmt_encoder.h',
                       'driver/rmt_tx.h', 'tinyusb_cdc_acm.h', 'class/cdc/cdc_device.h'):
            target = tmp / header
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text('#pragma once\n')
        (tmp / 'fake.h').write_text(COMMON)
        for name, source in [('vibration', VIBRATION), ('usb', USB), ('driver', DRIVER),
                             ('sht31', SHT31), ('environment', ENVIRONMENT), ('led', LED),
                             ('i2c_bus', I2CBUS)]:
            test = tmp / f'{name}.c'
            test.write_text(source)
            binary = tmp / f'test_{name}'
            subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Wextra',
                            '-Werror', '-Wno-unused-function', '-Wno-unused-variable',
                            '-fsanitize=' + os.environ.get('SANITIZERS', 'undefined'),
                            '-include', str(tmp / 'fake.h'),
                            '-I', str(tmp), '-I', str(ROOT / 'main'),
                            '-I', str(ROOT / 'main/accelerometer'),
                            '-I', str(ROOT / 'main/config'), '-I', str(ROOT / 'main/i2c_bus'),
                            '-I', str(ROOT / 'main/sht31'), '-I', str(ROOT / 'main/environment'),
                            str(test), '-lm',
                            '-o', str(binary)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=30)

if __name__ == '__main__':
    main()
