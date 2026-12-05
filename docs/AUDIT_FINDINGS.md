# amb_firmware — Full firmware audit: findings

**Status:** audit complete. AMB-FIX1 (AUD-02, AUD-05), AMB-FIX2 (AUD-06, AUD-10),
AMB-FIX3 (AUD-04, AUD-09, AUD-14; review corrections AUD-27/28/29/30),
AMB-FIX4 (AUD-03, AUD-11, AUD-19) and AMB-P3 (AUD-01/AMB39, PROTO01 activation).
The CDC session lifecycle (AUD-01/AMB39, AMB42, AMB43) is **provisionally
accepted** pending on-hardware validation — it is not claimed as fully proven
session isolation. Owner decisions recorded below and **not to be reopened**.

**Scope:** the whole `amb_firmware` tree — the operational JSON protocol
(`main/proto/`), the accumulated PROTO01 CSV implementation (`main/proto01/`,
P1+P2), USB CDC transport, SHT31, ADXL345, vibration DSP, environment/orientation,
LED, runtime, and the host/regression tests.

## Owner decisions (approved, final)

| Finding | Decision |
|---|---|
| AUD-02 — SHT31 autonomous recovery | **APPROVED** — implemented in AMB-FIX1 |
| AUD-06 — sample-loss detection/recovery | **APPROVED** — implement in AMB-FIX2 |
| AUD-08 — single pending reboot action | **REJECTED** — do not restrict reboot actions |
| AUD-10 — coherent sensor/measurement snapshots | **APPROVED** — implement in AMB-FIX2 |

## Finding status

| ID | Topic | Status |
|---|---|---|
| AUD-01 | CDC RX ↔ DTR teardown concurrency (AMB39) | **FIXED** in AMB-P3 |
| AUD-02 | SHT31 no autonomous recovery | **FIXED** in AMB-FIX1 |
| AUD-03 | Dead code | **FIXED** in AMB-FIX4 |
| AUD-04 | `led_beacon_start` ignores `esp_timer_create` | **FIXED** in AMB-FIX3 |
| AUD-05 | I²C bus handle not stored/released | **FIXED** in AMB-FIX1 |
| AUD-06 | FIFO overrun not directly detected | **FIXED** in AMB-FIX2 |
| AUD-07 | Legacy JSON silent frame drop | Deferred to P3 |
| AUD-08 | Single pending reboot action | **REJECTED** |
| AUD-09 | Deferred BOOTLOADER failure (`usb_cdc_prepare_download`) | **FIXED** in AMB-FIX3 |
| AUD-10 | Coherent sensor/measurement snapshots | **FIXED** in AMB-FIX2 |
| AUD-11 | Host test executables in the patch / `.gitignore` | **FIXED** in AMB-FIX4 |
| AUD-12 | `sht31_sensor.present` concurrency (part of AUD-10) | **FIXED** in AMB-FIX2 |
| AUD-14 | SHT31 diagnostics (probe/bus/reset failures) | **FIXED** in AMB-FIX3 |
| AUD-19 | Duplicate vibration APIs (old getters + `valid` redundancy) | **FIXED** in AMB-FIX4 |
| AUD-27 | LED beacon timer resource leak (re-arm failure) | **FIXED** in AMB-FIX3 |
| AUD-28 | LED regression accepts timer leak | **FIXED** in AMB-FIX3 |
| AUD-29 | LED stale callback lifecycle | **FIXED** in AMB-FIX3 |
| AUD-30 | Concurrent I2C diagnostic state | **FIXED** in AMB-FIX3 |

## Test results (exact)

| Suite | Command | Result |
|---|---|---|
| Host proto unit | `make -C test/proto_unit test` | `test_proto` 129 checks 0 failures · `test_dispatch` 649 checks 0 failures |
| DSP/USB/ADXL345/SHT31/env/LED/I2C regression | `python3 scripts/test_runtime.py` (UBSan) | vibration / USB / ADXL345 / SHT31 / environment / LED / I2C_BUS — all passed |
| Flashing workflow | `python3 scripts/test_flash.py` | 13 tests, 0 failures/errors |
| Firmware build | `idf.py build` (ESP-IDF v6.0.1) | clean, no warnings |

Classification per finding: **(D)** confirmed defect, **(R)** potential risk
requiring reproduction, **(I)** optional maintenance improvement. Severity
P0 (critical) > P1 (high) > P2 (medium) > P3 (low).

---

## P0 — none

## P1 — none

## P2

### AUD-01 — CDC RX task ↔ DTR callback teardown concurrency (AMB39) — fixed in AMB-P3

- **Files / lines:** `main/proto/proto_frame.c` (`proto_frame_reset` →
  `proto_line_reset`), `main/proto/proto_session.c` (`proto_session_reset` writes
  `s_handshake_done` and clears the ring), `main/proto/proto_init.c`.
- **Evidence:** the DTR callback `usb_cdc_line_state` runs in the TinyUSB task
  (core 0, priority 20 — `main/usb_cdc/usb_cdc_init.c`), while the RX task
  (`main/usb_cdc/usb_cdc_rx.c`, core 0, priority 19) runs `proto_feed` →
  `proto_dispatch_line`. On a single core the TinyUSB task preempts the RX task.
  A direct `proto_session_reset`/`proto_frame_reset` from the callback would race
  the RX task's admit→execute→record window.
- **Trigger sequence:** RX task executes `STATE_VIBRATION` (admit → consume
  accumulators → about to record); the host de-asserts DTR → TinyUSB task runs
  `proto_session_reset()` (clears `s_handshake_done` and the ring); the RX task
  resumes and `proto_action_record`s its id, repopulating the cache of the new
  session and possibly transmitting a response into it.
- **Fix (AMB-P3):** the DTR callback now only *requests* a reset via two atomic
  flags (`proto_request_session_reset` on deassert, `proto_request_frame_reset`
  on assert); the RX task applies them at the start of the next `proto_feed`,
  before any new bytes.  The parser, handshake flag and replay cache are thus
  owned exclusively by the RX task.  The existing `usb_cdc_tx_reset`
  (`s_reset_pending`) already prevents an old-session response from being queued
  after a reconnect.  No generation counter was needed: a reset is never applied
  mid-dispatch, and an already-executed side effect is never rolled back.
- **MOUNT defect recorded (not reproduced):** MOUNT's `proto_on_conn` calls
  `proto_session_reset`/`proto_frame_reset` directly from the TinyUSB task, with
  `s_handshake_done` as a plain bool and `proto_frame_reset` a direct
  `proto_line_reset` — the same race, now avoided in AMB by deferral.
- **Regression test:** host tests drive the request flags and assert the deferred
  reset drops a partial line, clears the cache on disconnect (a same-id retry
  re-executes), and revokes authorization; plus a CDC/DTR on-hardware test.
- **Product decision:** no.

### AUD-02 — SHT31 has no autonomous recovery — (R)

- **File / lines:** `main/sht31/sht31_init.c` (`sht31_init` sets `present` only
  on a successful boot probe), `main/environment/environment.c`
  (`environment_update` skips reads when `!sht31_is_present()`).
- **Evidence:** `sht31_is_present()` returns a flag set once at boot; there is
  no re-probe/reconfigure path. The ADXL345, by contrast, has
  `accelerometer_recover()` (bus reset + reconfigure) invoked from
  `vibration_poll`'s `needs_recovery` path.
- **Trigger sequence:** the SHT31 is absent or unresponsive at boot (loose
  connection, power glitch) and later becomes available → ambient/humidity/dew
  remain "absent" forever, until a reboot.
- **Impact:** ambient temperature/humidity/dew point are lost until reboot;
  asymmetric with the accelerometer's recovery behaviour.
- **Minimal fix:** add an `sht31_recover()` (bus reset + re-probe + reconfigure,
  mirroring `accelerometer_recover`) called periodically from the runtime loop
  when `!sht31_is_present()`, guarded by a retry cadence. **Requires owner
  approval** if the current boot-only probe was an intentional decision.
- **Regression test:** host test in the `test_runtime.py` style: boot-absent
  sensor recovers after a successful re-probe, with no retry storm.
- **Product decision:** yes (decide whether boot-only presence is intended).

## P3

### AUD-03 — Dead code — fixed in AMB-FIX4

- **Files:** `main/proto/proto_json.c` (`proto_json_get_object`,
  `proto_json_get_int64`), `main/proto/proto_session.c` (`proto_config_rev_bump`),
  `main/environment/environment.c` (`environment_get_ambient_c`,
  `environment_get_humidity_pct`, `environment_get_dew_point_c`),
  `main/accelerometer/accelerometer_read.c` (`accelerometer_read_sample`),
  `main/accelerometer/accelerometer_init.c` (`accelerometer_is_present`).
- **Evidence:** defined but never called in production (grep across `main/`).
- **Impact:** maintenance noise; the individual environment getters return the
  seed values even when invalid, a latent footgun if ever used.
- **Minimal fix:** remove, or (for the JSON helpers) keep until the JSON
  protocol is retired in P3.  Fixed in AMB-FIX4 (JSON helpers kept).
- **Regression test:** none (compile + existing suites).
- **Product decision:** no.

### AUD-04 — `led_beacon_start` ignores `esp_timer_create` result — (I)

- **File / lines:** `main/led/led_beacon.c` (`led_beacon_start`).
- **Evidence:** `esp_timer_create(&args, &s_beacon_timer)` return value is
  discarded; `beacon_tick(NULL)` then calls `esp_timer_start_once(s_beacon_timer,
  …)` unconditionally.
- **Trigger sequence:** timer creation fails (e.g. heap exhaustion) → the beacon
  tick runs with a NULL/invalid handle.
- **Impact:** crash/misbehaviour of the error beacon under memory pressure.
- **Minimal fix:** check the return value and skip the beacon if creation fails.
- **Regression test:** optional (stub `esp_timer_create` failure).
- **Product decision:** no.

### AUD-05 — I²C bus not released on `i2c_master_bus_add_device` failure — (I)

- **Files:** `main/sht31/sht31_init.c`, `main/accelerometer/accelerometer_init.c`.
- **Evidence:** both return after `i2c_master_bus_add_device` fails without
  `i2c_del_master_bus`.
- **Impact:** a leaked bus handle at init (two I²C controllers available; the
  device is then absent). Non-fatal, init-only.
- **Minimal fix:** `i2c_del_master_bus` on the failure path (or reuse the
  existing bus on the next attempt, as the ADXL345 already does).
- **Regression test:** extend `test_runtime.py` DRIVER case.
- **Product decision:** no.

### AUD-06 — ADXL345 FIFO overrun not directly detected — (I)

- **File / lines:** `main/vibration/vibration.c` (`vibration_poll`) and
  `main/accelerometer/accelerometer_fifo.c` (`accelerometer_fifo_entries` masks
  `status & 0x3F`).
- **Evidence:** the guard `entries > VIB_FIFO_MAX_SAMPLES` (32) can never fire
  because `entries` is a 6-bit field (0–63) of a 32-deep FIFO; overrun (samples
  dropped in stream mode) is only caught indirectly by the 250 ms stale timeout.
- **Impact:** a sub-250 ms overrun window could integrate a slightly truncated
  interval without resetting — a minor accuracy edge, not a crash.
- **Minimal fix:** read the FIFO_STATUS overrun/trigger indication (or treat
  `entries == 32` as a likely overrun) — optional; the stale timeout already
  bounds the worst case.
- **Regression test:** optional.
- **Product decision:** no.

### AUD-07 — JSON protocol silently drops malformed/partial frames — (I)

- **File / lines:** `main/proto/proto_frame.c` (`proto_drain` drops bodies not
  shaped `{ … }`; `proto_feed` drops a partial frame idle past
  `PROTO_RX_STUCK_US`).
- **Evidence:** no response is emitted for these cases; the gateway relies on
  its own timeout/reconnect.
- **Impact:** acceptable for the operational JSON protocol (single gateway
  client); noted because the CSV replacement correlates instead. No action until
  the JSON protocol is retired.
- **Product decision:** no.

---

## Additional findings (added during owner review)

### AUD-08 — Single pending reboot action — REJECTED

A proposal to restrict RESET/BOOTLOADER to one pending reboot was **rejected**:
no global exclusion of pending reboot actions, no reboot-pending flag, no extra
restrictions between RESET and BOOTLOADER, no new BUSY codes. The approved
idempotency (per-id replay) is unchanged.

### AUD-09 — Deferred BOOTLOADER failure — fixed in AMB-FIX3

`main/proto01/proto_action.c` `bootloader_timer_cb` calls
`usb_cdc_prepare_download()`; its error path and whether a failure can leave USB
partially disabled must be reviewed (diagnostics, resource release, coherent
state). `OK` stays "scheduled", never "completed". Fixed in AMB-FIX3.

### AUD-10 — Coherent sensor/measurement snapshots — approved, AMB-FIX2

`vibration_get_enabled()`, `vibration_get_healthy()`, `vibration_take_reading()`
and `vibration_get_orientation()` must report availability, health, validity and
measurements from one coherent snapshot (reuse the existing mutex; preserve the
capture+reset atomicity and `STATE_VIBRATION` idempotency).

**AUD-12 (mandatory part of AUD-10):** `sht31_sensor.present` now changes during
operation (autonomous recovery) and is read concurrently by the proto handlers
(`main/proto/proto_state.c`, `main/proto01/proto_state.c`) and by
`environment_update` (main-loop task). Synchronise access and report
availability, validity and ambient measurements from one coherent snapshot —
prefer the existing `EnvironmentReading` mutex; add no separate mutex without a
demonstrated need. To be fixed in AMB-FIX2.

### AUD-11 — Host test executables in the patch — fixed in AMB-FIX4

`test/proto_unit/test_proto` and `test/proto_unit/test_dispatch` are build
artifacts and must be excluded via `.gitignore`. Fixed in AMB-FIX4.

### AUD-19 — Duplicate vibration APIs — fixed in AMB-FIX4

After FIX2, `vibration_take_reading()`, `vibration_get_enabled()`,
`vibration_get_healthy()` and `vibration_get_orientation()` have no remaining
production consumers (the handlers use `vibration_take_snapshot()` /
`vibration_take_orientation_snapshot()`); `VibrationSnapshot.valid` duplicates
`VibrationSnapshot.reading.valid`. Removed the unused getters and the redundant
field in AMB-FIX4 (`vibration_get_healthy()` is retained — LED/STATE_DEVICE use it).

---

## FIX2 — technical decisions (AUD-06, AUD-10, AUD-12)

### AUD-06 — FIFO discontinuity detection (ADXL345 Rev. G, pp. 20/21/27)

- **FIFO mode:** stream (`FIFO_CTL=0x80`), 100 Hz (`BW_RATE=0x0A`), 32-deep.
- **Overrun indication:** `INT_SOURCE` (0x30) bit 0 (`Overrun`). In stream mode
  it is set when the FIFO fills — continuity becomes **uncertain**, not a proven
  sample count lost. `FIFO_STATUS` (0x39) only reports entries (0–32) and
  `FIFO_TRIG`; it has no overrun bit.
- **Clearing:** the `Overrun` flag is cleared by reading the **DATA registers**
  (0x32–0x37), **not** by reading `INT_SOURCE`. It is therefore read **before**
  consuming the FIFO; a stale flag is cleared in `configure_sensor` by a dummy
  DATA-register read.
- **Policy:** `accelerometer_fifo_overrun()` (now `esp_err_t` with an out
  parameter) is read before the FIFO drain. A set flag → conservative reset of
  accumulators and filter re-seed (existing `reset_accumulators` +
  `s_first_sample`), so samples on either side are never integrated as
  consecutive. An I2C failure reading `INT_SOURCE` is a fault (increments
  `s_consec_fail` → recovery), never interpreted as "no overrun".
- **Drain interruption (AUD-20, AUD-23):** the acquisition elapsed time is
  measured from the occupancy read (`esp_timer_get_time()` before
  `accelerometer_fifo_entries`) through the end of the drain.  The budget is the
  free-slot fill time only — `(VIB_FIFO_MAX_SAMPLES − entries) ×
  VIB_SAMPLE_PERIOD_US` — with **no credit** for slots the drain may not have
  released during a preemption.  Exceeding it implies a preemption and the block
  is discarded.  Limitation: this is a conservative heuristic (false-positive
  discards for near-full FIFOs are acceptable and are also covered by the 250 ms
  stale timeout), not an absolute continuity guarantee.
- **Stale orientation (AUD-26):** `vibration_take_orientation_snapshot().healthy`
  is now `s_enabled && !s_failed && !s_first_sample`, so a discard (which re-arms
  `s_first_sample`) prevents publishing the previous gravity as healthy until a
  trustworthy sample reinitialises the DSP.  The VIBRATION snapshot's `healthy`
  is unchanged (its `valid` flag already reports "no samples").
- **Discard vs re-seed (AUD-24):** when continuity is uncertain (overrun or a
  slow drain), the whole block is **discarded** (no sample is integrated) and the
  DSP state is reset, resuming from a trustworthy sequence on the next poll.  A
  merely stale/failed filter state (long gap or recovery) still re-seeds from the
  fresh block.
- **Dummy DATA read (AUD-21):** the stale `DATA_READY`/`Overrun` flag is cleared
  in `configure_sensor` by a single 6-byte `i2c_master_transmit_receive` read of
  DATAX0–DATAZ1 (not six 1-byte reads, which could discard the other sample
  bytes, per "Retrieving Data from FIFO"); the result is checked (logged
  best-effort on failure).
- **Recovery:** unchanged; an overrun does not trigger a re-probe (it is a
  scheduling gap, not a sensor fault).

### FIX2 review corrections status

| ID | Topic | Status |
|---|---|---|
| AUD-16 | Overrun detection order / stream-mode "FIFO filled" semantics | FIXED |
| AUD-17 | `accelerometer_fifo_overrun` `esp_err_t` interface + I2C error propagation | FIXED |
| AUD-18 | Hardware-faithful regression tests (latch clear on DATA read, I2C failure) | FIXED |
| AUD-19 | Duplicate vibration APIs (`valid` redundancy, old getters) | Deferred to FIX4 |
| AUD-20 | Discontinuity during FIFO drain (drain-duration bound) | FIXED |
| AUD-21 | Dummy DATA reads (single 6-byte read + result check) | FIXED |
| AUD-22 | FIFO test realism / measurement integrity | FIXED |
| AUD-23 | Occupancy-dependent drain bound | FIXED |
| AUD-24 | Compromised block discarded (not integrated) | FIXED |
| AUD-25 | Regression coverage (multi-sample block, occupancy, normal operation) | FIXED |
| AUD-26 | Stale orientation after block discard | FIXED |

### AUD-10 / AUD-12 — coherent snapshots

- `vibration_take_snapshot()` returns `enabled`/`healthy`/`valid`/`reading` in one
  mutex acquisition (capture+reset stays atomic; `STATE_VIBRATION` replay/
  idempotency preserved). `vibration_take_orientation_snapshot()` returns
  `enabled`/`healthy`/`orientation` in one acquisition. Both the JSON and PROTO01
  handlers use them; the sensor mutex is never held during serialization or TX.
- `EnvironmentReading` now carries `present` and `valid` under the existing
  environment mutex; `environment_update` caches the post-recovery presence and
  `environment_get_reading()` returns a coherent (present, valid, measurements)
  snapshot. The proto handlers read `e.present` instead of `sht31_is_present()`,
  so `sht31_sensor.present` is now only accessed by the main-loop task.

### Tests added

- `test_runtime.py`: ADXL345 overrun (INT_SOURCE bit), vibration overrun →
  filter reset / window invalidation, vibration coherent snapshot, environment
  coherent snapshot (absent / present-but-invalid / recovered).
- Host proto suites unchanged (test_proto 129, test_dispatch 639) and pass.

### Physical validations pending

- ADXL345 overrun behaviour (a real FIFO overflow under a delayed poll) and the
  recovery policy are not yet exercised on hardware.
- Snapshot coherence and `sht31_sensor.present` concurrency are single-task in
  the host test; the RX-task vs main-loop interleaving needs CDC on-hardware
  validation (P3).

---

## FIX3 — technical decisions (AUD-04, AUD-09, AUD-14)

### AUD-04 — LED timer lifecycle

- The beacon now uses a **single persistent, reusable esp_timer**, created once in
  `led_beacon_init()` (from `led_init`) and never deleted.  This removes the
  create/delete lifecycle entirely: a stop only stops the timer, and a failed
  re-arm can no longer leak a handle (AUD-27).
- `esp_timer_create()` and `esp_timer_start_once()` results are checked; neither
  the NULL/invalid-handle crash nor the silent re-arm failure remains.
- The handle, the `s_beacon_running` flag and the phase are guarded by the
  existing `led_mutex`; the callback's whole body runs in one critical section.
  `led_set_color()` is split into `led_set_color_locked()` (no internal lock) so
  the color and the re-arm are atomic with respect to `led_beacon_stop()`.
- A failed `esp_timer_create()` logs once and `led_beacon_start()` falls back to
  a solid color.  A failed `esp_timer_start_once()` inside the tick logs once,
  sets `s_beacon_running = false` and falls back to a solid color; the retained
  handle is simply re-armed by the next start.
- `led_beacon_stop()` only clears `s_beacon_running` and does a best-effort
  `esp_timer_stop()` — the persistent timer is never deleted.  LED patterns and
  timing (200/100/200/900 ms) are unchanged.

### AUD-27/28/29 — LED timer ownership, regression and stale callback (review)

- **AUD-27 (leak):** the previous FIX3 nulled `s_beacon_timer` on a failed re-arm,
  orphaning the allocated one-shot (its "released on the next start" comment was
  wrong).  With the persistent timer the handle is allocated once and reused, so
  there is no leak path to reason about.
- **AUD-28 (regression):** the LED suite now asserts real ownership — `create`
  stays at 1 and `delete` stays at 0 across repeated start/stop, a restart and a
  re-arm failure (i.e. resources do not accumulate).
- **AUD-29 (stale callback):** a stale tick (a previous animation's fire delayed
  past a stop/start) is detected by the persistent timer's own active state, not
  by a timing bound: `beacon_tick` checks `esp_timer_is_active()` under
  `led_mutex` and returns if the timer is already armed (re-armed by the new
  animation), so it neither re-arms an already scheduled timer nor mistakes that
  `ESP_ERR_INVALID_STATE` for a re-arm failure.  A tick observed while stopped
  returns on `s_beacon_running == false`; a tick that runs before the stop re-arms
  and is cancelled by `esp_timer_stop`.  No generation counter is added.  The
  regression stub models the armed state and rejects starting an already-armed
  timer, and drives stop → restart → old callback.

### AUD-09 — Deferred BOOTLOADER failure

- `usb_cdc_prepare_download()` uninstalls the TinyUSB (OTG CDC) driver first,
  then creates the Serial-JTAG PHY for the ROM download.  Two failure modes:
  `tinyusb_driver_uninstall()` fails → the CDC is left intact (coherent); the
  uninstall succeeds but `usb_new_phy()` fails → the device is left **without
  USB** (partially disabled).
- `bootloader_timer_cb` (JSON and PROTO01) now diagnoses the failure and, instead
  of returning silently into a possibly USB-less device, reboots **normally**
  (without the force-download bit) so the device comes back with a working CDC.
  The successful path (`RTC_CNTL_FORCE_DOWNLOAD_BOOT` + `esp_restart()`) is
  unchanged.
- `OK` stays "accepted/scheduled": the response and the idempotency entry are
  recorded before the deferred callback, and a deferred failure never changes
  them (verified by the new replay test — a same-id retry still returns OK and
  never re-executes the prepare).
- Timer resources: `schedule_reboot()` already releases the timer on a
  create/start failure; the deferred callback always ends in `esp_restart()`,
  which reclaims the one-shot handle.  No leak path remains.

### AUD-14 — SHT31 diagnostics

- The per-attempt `probe attempt %d/3 failed` log is removed (three lines per
  probe); the boot path emits a single consolidated `not present after 3 attempts`
  message.
- **Bus creation:** `i2c_bus_create()` logs a creation failure once per port (a
  per-port flag array cleared when that port next succeeds), so a persistent
  failure is not re-logged on every autonomous retry.  This also quietens the
  ADXL345's identical path without changing its functional behaviour.

### AUD-30 — Concurrent I2C diagnostic state (review)

- The initial per-port fix used a single `uint32_t` bitmask with unsynchronized
  read-modify-write, which SHT31 (main-loop task) and ADXL345 (RX task) recovery
  could race on.  It is replaced by an independent `bool s_bus_failed[I2C_NUM_MAX]`
  array: each port is owned by one sensor module, so each element is read/written
  only by that module's task — no shared state, no mutex.
- The port index is bounds-checked (`(unsigned) port < I2C_NUM_MAX`) before the
  array is touched, so an invalid port (e.g. `I2C_NUM_MAX`) cannot index out of
  bounds.
- A new `test_runtime.py` `I2C_BUS` suite compiles the real `i2c_bus.c` (not the
  sensor-test stubs), stubs `i2c_new_master_bus`, and counts `ESP_LOGE` calls to
  assert once-per-port logging, per-port independence, clearing on success and
  the bounds check.
- **Recovery reset/probe:** `sht31_recover()` now reports the specific reason —
  `bus reset failed` or `probe failed` — once per present→absent transition via
  a single `s_absent_logged` flag (set at a failed boot probe, cleared on
  recovery).  The environment module still reports the healthy ↔ unhealthy
  measurement transition once.
- No generic logging framework; recovery timing, presence/validity semantics and
  measurement validity are unchanged (all existing SHT31 / environment
  regressions still pass).

### Tests added (FIX3)

- `test_runtime.py` LED suite (production `led_beacon.c` + `led_set_state.c` with
  RMT/esp_timer stubs): timer creation failure → solid fallback, no crash; normal
  200/100/200/900 ms pattern and color; `led_beacon_stop()` stops the persistent
  timer (never deletes it) and a late tick does not re-arm or set color; restart
  reuses the same timer with the phase reset; initial scheduling failure and a
  later re-arm failure → solid fallback with the timer retained; a stop → restart
  → old-callback scenario with a stub that models the armed state and rejects
  starting an already-armed timer; repeated start/stop never accumulates timer
  resources (`create` stays 1, `delete` stays 0).
- `test_runtime.py` I2C_BUS suite (production `i2c_bus.c` with a
  `i2c_new_master_bus` stub and an `ESP_LOGE` counter): once-per-port failure
  logging, per-port independence, clearing on success, and the port-index bounds
  check.
- `test_dispatch.c` `test_bootloader_prepare_failure`: a deferred prepare failure
  does not set the force-download bit, reboots, and a same-id retry replays the
  cached OK without re-executing.  `test_bootloader_callback` now also asserts
  the force-download bit is set on the success path.

### Physical validations pending (FIX3)

- LED timer behaviour on hardware (create/start failure fallback, stop/callback
  interleaving) is host-tested with stubs; the RMT/esp_timer interleaving on
  real silicon is not yet exercised.
- The deferred BOOTLOADER failure recovery (reboot to restore USB) is verified
  by the host test and compilation only; the `usb_new_phy` failure path is
  OOM-only and not reproducible on hardware without fault injection.

---

## FIX4 — technical decisions (AUD-03, AUD-11, AUD-19)

### AUD-03 — dead code removed

Removed after verifying every production and test consumer:

| Removed | Former consumers |
|---|---|
| `environment_get_ambient_c()` / `_humidity_pct()` / `_dew_point_c()` | none — replaced by `environment_get_reading()` |
| `accelerometer_read_sample()` (and `main/accelerometer/accelerometer_read.c`) | none in production; only the DRIVER host test (assertions migrated) |
| `accelerometer_is_present()` | none in production; only the DRIVER host test (assertions migrated) |
| `proto_config_rev_bump()` | none — `config` `set` is still `NOT_SUPPORTED` |

Kept (still required): `proto_json_get_object()` / `proto_json_get_int64()` (JSON
protocol helpers, retired in P3 per the original decision), `environment_get_reading()`,
`environment_ambient_valid()`, and the internal `accel_sensor.present` field (the
FIFO readers still guard on it).

### AUD-19 — vibration API consolidation

- Removed the superseded `vibration_take_reading()`, `vibration_get_enabled()` and
  `vibration_get_orientation()`.  Their only consumers were the host tests
  (`test_runtime.py` VIBRATION suite) and the host stubs (`test/proto_unit/stubs.c`),
  all migrated to `vibration_take_snapshot()` / `vibration_take_orientation_snapshot()`.
- Kept `vibration_get_healthy()` — still required by `led_update()` and both
  STATE_DEVICE handlers.
- Removed the redundant `VibrationSnapshot.valid`; `VibrationSnapshot.reading.valid`
  is now the single validity indicator (the two were always equal).  Both STATE
  handlers now read `snap.reading.valid`.
- Snapshot coherence, atomic accumulator consumption and STATE_VIBRATION
  idempotency are unchanged; the migrated tests assert the same functional
  behaviour.

### AUD-11 — generated artifacts

`.gitignore` now excludes `test/proto_unit/test_proto` and
`test/proto_unit/test_dispatch`.

---

## P3 — technical decisions (AUD-01/AMB39, PROTO01 activation)

### AUD-01 / AMB39 — deferred DTR teardown (coherent session lifecycle)

- The TinyUSB DTR callback never mutates parser/session state.  It only bumps the
  session epoch and sets atomic flags (`proto_request_session_reset` on deassert,
  `proto_request_frame_reset` on assert); the parser, handshake flag and replay
  cache are owned exclusively by the RX task.
- The RX task's drain loop runs the TX clear, RX flush and protocol service
  **before each read**, so a teardown between chunks is observed and each chunk is
  acquired under the current session epoch.  The epoch is captured before the
  reset is applied, so a teardown racing the service is seen as an epoch mismatch.
- Every dispatched line and every queued response is gated on that captured
  epoch: a teardown during acquisition, dispatch, cache insertion or TX queueing
  refuses the remaining commands and drops their responses.  An already-executed
  side effect is never rolled back.
- TX clear is requested on **both** DTR transitions (the old session's queued
  bytes are dropped); RX flush is requested on deassert.

### TinyUSB guarantees (verified against the installed esp_tinyusb/tinyusb)

- `tud_cdc_n_write` (queue) copies to the TX FIFO and does not check DTR;
  `tud_cdc_n_write_flush` claims the IN endpoint and initiates the transfer
  (delivery depends on the host polling it); `tud_cdc_n_write_clear` and
  `tud_cdc_n_read_flush` only clear the FIFOs, not an in-flight endpoint transfer.
- A DTR transition invokes `tud_cdc_line_state_cb` in the TinyUSB task (priority
  20) without flushing FIFOs; a physical USB bus reset clears both FIFOs.  The
  TinyUSB task preempts the RX task (priority 19) at instruction granularity.
- **Implementation guarantees:** per-chunk epoch capture, deferred TX/RX/proto
  resets, epoch-gated admission and TX, the `s_reset_pending` re-check.
- **TinyUSB guarantees:** `write_clear`/`read_flush` clear queued bytes; the TX
  FIFO is overwritable when disconnected.  **Hardware/limitations (physical
  validation):** the check-to-write window and an in-flight endpoint transfer
  after `write_clear`, and a fast close→reopen dropping the first handshake.
  These are not claimed to be fully isolated by atomic checks alone.

### P3 review corrections (AMB41–AMB49)

- **AMB41 — coalesced admission.** The session epoch is captured per acquisition
  and re-checked per line, so a teardown between the lines of a coalesced block
  refuses the remaining commands.  Coverage is via the real feed path, not a
  production test hook.
- **AMB42 — TX session isolation.** `proto_send_payload` refuses to transmit when
  the session epoch changed since acquisition; `usb_cdc_send` re-checks
  `s_reset_pending` immediately before `write_queue`; TX clear is requested on
  both transitions.
- **AMB43 — pending RX data.** The RX FIFO is flushed before each drain's first
  read; a fast close→reopen may drop the first handshake (the host re-sends it).
- **AMB44 — flashing correlation.** `flash.py` ignores unrelated/stale lines until
  the deadline and only validates a correlated (cmd+id) response; explicit
  rejection aborts, an ambiguous result proceeds to ROM detection without
  re-sending BOOTLOADER.
- **AMB45 — flashing ids.** Request ids are the increasing nonzero values 1 and 2;
  `secrets` is removed.
- **AMB46/AMB47 — flashing grammar (owner rule).** The HANDSHAKE is used only for
  protocol authorization (`result`) and response correlation (`cmd`/`id`).
  Identity, device-type, firmware-identity and firmware-version fields are
  **deliberately not validated** — the operator selects the board and firmware,
  and flashing must not enforce product identity or compatibility.  `_u32` accepts
  ASCII decimal digits only; the `_text` identity/firmware validator is removed.
- **AMB48 — BOOTLOADER outcomes.** A correlated BOOTLOADER response is parsed
  strictly: a well-formed `result≠0` is an explicit rejection (abort); a malformed
  response (wrong arity or non-u32 result) is an **ambiguous** outcome (proceed to
  ROM verification), never an abort.
- **AMB49 — flashing exceptions.** `FlashError` (correlation/authorization failure
  or explicit BOOTLOADER rejection) aborts; `TimeoutError`/`ValueError`/
  `SerialException`/`OSError` (ambiguous completion, malformed framing, or an
  already-ROMed device) proceeds to safe ROM verification without re-sending
  BOOTLOADER.

### P4 registration

- Bounded HANDSHAKE retries with increasing ids, for when reconnect-related RX
  FIFO flushing discards the first handshake request.  Retries must not be
  generalized to side-effecting commands (RESET/BOOTLOADER/STATE_VIBRATION).

### Outstanding physical validation (unchanged)

### PROTO01 activation

- The CSV implementation is the single production protocol directory
  (`main/proto/`); the legacy JSON protocol, framing, JSON parser, capabilities,
  CONFIG mock, CONTROL and unused helpers are removed, along with the now-unused
  `nvs_flash` dependency and `nvs_flash_init()`.
- `proto_init()` wires `proto_feed` (RX) and the deferred `proto_on_conn`, and
  `proto_session_init()` preserves boot-id.  Framing, handshake, validation,
  correlation, error precedence, full-response idempotency, explicit-length
  transmission, sensor snapshots and the BOOTLOADER recovery path are preserved.
- Firmware version `0.1.0` is the approved source of truth (`AMB_FIRMWARE_VERSION`).
- `scripts/flash.py` now speaks CSV: a fully-validated HANDSHAKE, then BOOTLOADER
  (accepted / explicit-rejection / ambiguous), then safe ROM detection.  The first
  CSV build on a JSON-firmware board still uses the pre-migration JSON workflow.

---

## Minimal correction plan (grouped by subsystem)

- **Concurrency / session (AUD-01 — done in P3).** DTR-initiated resets are
  deferred to the RX task via atomic flags; the parser, handshake flag and replay
  cache are owned exclusively by the RX task.
- **Sensors (AUD-02, AUD-05 — done in FIX1; AUD-06, AUD-10 — FIX2; AUD-14 — FIX3).**
  `sht31_recover()` and bus-handle reuse are implemented; FIFO overrun surfacing
  and coherent snapshots are FIX2; the SHT31 probe diagnostics are FIX3.
- **LED / actions (AUD-04, AUD-09 — done in FIX3).** `esp_timer_create`/`start_once`
  results are checked, the beacon state is mutex-guarded with a solid-color
  fallback, and the deferred BOOTLOADER failure path reboots to restore USB.
- **Cleanup (AUD-03, AUD-11, AUD-19 — done in FIX4).** Dead code removed,
  test binaries excluded via `.gitignore`, and the vibration API consolidated
  onto the snapshot functions.

No finding requires changing sensor algorithms, units, precision, sampling rate,
calibration, ISO classification or any approved PROTO01 decision.
