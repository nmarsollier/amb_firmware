# PROTO01 — Internal AMB wire protocol: technical specification

**Status:** consolidated specification, owner decisions A–I approved (§15). This
revision resolves the AMB08–AMB15 defects. Specification only — **no
implementation, no commit, no flash** until the consolidated specification is
approved.

**Repositories:** `~/Dev/amb_firmware` (this firmware) and `~/Dev/mount_panel`
(the Go gateway). The normative reference for the shared wire contract is
`~/Dev/mount_firmware/docs/PROTO01_SPECIFICATION.md` and the PROTO01
implementation in `mount_firmware/main/proto/`. Framing, parser, handshake,
session, correlation, validation and recovery are **identical** to MOUNT and are
incorporated by reference (§10, §12); only the AMB command catalog (§5), the AMB
idempotency extension (§7) and the AMB detection/recovery sequence (§13.3) are
defined here.

## 1. Scope and governance

Read `CLAUDE.md` in both repositories and `main/proto/README.md` here. The code
on disk is the single source of truth for current behaviour; owner decisions and
approved contracts take precedence over both implementation and tests. Report
conflicts before implementing.

Replace the current AMB length-prefixed JSON protocol with the same restricted
positional CSV line protocol MOUNT uses, with an AMB-specific command catalog.
**No change to the sensors, sampling, DSP, units, precision or functional
behaviour** — only the wire encoding changes. SHT31 ambient/humidity + Magnus
dew point, ADXL345 100 Hz vibration RMS/peak (milli-g / µm/s) with ISO 10816-1
zone, orientation pitch/roll, the status LED, and the button-less
bootloader-flashing path are all preserved.

## 2. Coordinated migration and compatibility

- **One protocol, four device-specific catalogs, no build flag, no dual
  protocol.** After migration the AMB firmware speaks only CSV; the JSON parser
  and length framing are removed. No JSON/CSV fallback in the firmware.
- **Reuse MOUNT's transport.** The gateway's shared `internal/proto` transport
  gains a single CSV line-framing path, used by both the mount client and the AMB
  client. AMB must **never** develop a second, independent CSV transport.
- **Verified checkpoints (facts).** `amb_firmware` branch `main` @ `b537e79`
  (clean). `mount_firmware` branch `main` @ `3cef132` — CSV PROTO01 is
  implemented and live there. `mount_panel` is checked out on branch
  `unificacion` @ `c3bf4c3`; **no CSV transport exists in `mount_panel` on
  either `main` or `unificacion`** (both still frame length-prefixed JSON). The
  gateway CSV transport is therefore a shared prerequisite that does not exist
  yet; AMB lands on it, not ahead of it.
- **EAF/FAN stay on their JSON accessory protocol** (`device_id` `eaf`/`fan`,
  string error codes — no numeric collision with this catalog). AMB is the first
  accessory to leave JSON.
- **Safe coexistence during transition (JSON EAF/FAN vs CSV MOUNT/AMB).** The
  two framings do not self-synchronise with each other; a deterministic
  detection/recovery sequence based on the existing DTR teardown is required
  (§13.3).
- **Preserve RESET and BOOTLOADER** (§5.6/§5.7) including the flashing procedure
  (`scripts/flash.py`, `scripts/enter_download.py`) and its tests
  (`scripts/test_flash.py`), migrated to CSV (§13.4).

## 3. Unified message grammar (identical to MOUNT §3)

Every message is a single LF-terminated line of comma-separated fields. There
is **no success boolean**; `result` is the only status field.

Request:

```
<cmd>,<id>[,<field>...]\n
```

Response:

```
<cmd>,<id>,<result>[,<field>...]\n
```

- `cmd` — numeric command id (first field).
- `id` — `u32` request id echoed back (`0` is allowed and disables idempotency;
  the gateway assigns ids `1..n` monotonically).
- `result` — the only status field. `0` = success; any nonzero value is a
  stable numeric error code (§8).
- On success (`result=0`) the command's success fields follow in a fixed order.
- On failure (`result≠0`) the fixed failure fields follow (usually none; the
  error code is the payload). No human-readable error text is transmitted.

Every command has an exact, fixed request arity and response arity (§5).

## 4. Handshake (identical to MOUNT §4 + E168/E171)

Command `0`. **Mandatory** before any other command, and repeated after every
connection, reconnection, or detected firmware reset.

Request:

```
0,<id>,<client_proto>\n
```

`client_proto` is the gateway's protocol version. The firmware compares it to
its own; the value is used only for this equality check and for logging. No
version ranges, no negotiation.

Response, **compatible** (`result=0`):

```
0,<id>,0,<proto>,<device_type>,<device_id>,<firmware_version>,<boot_id>\n
```

Response, **incompatible** (`result=3`):

```
0,<id>,3,<proto>\n
```

Handshake fields:

| Field | Type | Meaning |
|---|---|---|
| `proto` | uint | CSV wire protocol version (`2`), independent of firmware version |
| `device_type` | uint (§6.1) | `1` = accessories |
| `device_id` | string | `"amb"` — the device identity (distinguishes amb/eaf/fan) |
| `firmware_version` | string | firmware build version (`"0.1.0"`, from `proto_capabilities.c`) |
| `boot_id` | uint32 decimal | per-boot identity |

The handshake carries the full identity; there is no separate CAPABILITIES
command (§15-C) and no `name` field on the wire.

**Authorization semantics — exactly MOUNT's dispatch (E168/E171), in precedence
order:**

1. `cmd` **unrecoverable** → answer `0,0,1`; **no revocation** (the line cannot
   be identified as HANDSHAKE).
2. `cmd` identifiable as HANDSHAKE (`cmd == 0`) but `id` **unrecoverable** →
   **revoke** authorization and answer `0,0,1`.
3. HANDSHAKE with a recoverable `id` that **collides** with a cached id under a
   different command → **revoke** and answer `0,<id>,1` (`INVALID_REQUEST`).
4. HANDSHAKE with **wrong arity** (`n ≠ 3`) or **non-numeric `client_proto`** →
   **revoke** and answer `0,<id>,1` (`INVALID_REQUEST`).
5. HANDSHAKE with a **version mismatch** → **revoke** and answer
   `0,<id>,3,<proto>` (`INCOMPATIBLE_PROTOCOL`).
6. Success → set `handshake_done = true` and answer the compatible response.

Every revoking path (2–5) sets `handshake_done = false` but **never clears the
idempotency cache** — the cache is cleared only on real teardown (disconnect) or
reboot (§12). This reproduces MOUNT's
`proto_dispatch_line`/`proto_handle_handshake` verbatim; AMB introduces no policy
of its own.

Example (compatible, id 1, proto 2, accessories "amb"):

```
0,1,2\n            →  0,1,0,2,1,amb,0.1.0,383890973\n
```

Example (incompatible):

```
0,1,1\n            →  0,1,3,2\n
```

## 5. Command catalog

Every command has a fixed arity. Arity below is the number of fields after the
`cmd,id` prefix (request) or after `cmd,id,result` (success response).

| # | Command | Request args | Success args | Notes |
|---|---|---|---|---|
| 0 | HANDSHAKE | 1 (`client_proto`) | 5 | §4 |
| 1 | Reserved — CAPABILITIES | — | — | id reserved; no command |
| 2 | STATE_DEVICE | 0 | 4 | §5.1 |
| 3 | STATE_ENVIRONMENT | 0 | 5 | §5.2 |
| 4 | STATE_VIBRATION | 0 | 20 | §5.3; read-and-reset |
| 5 | STATE_ORIENTATION | 0 | 6 | §5.4 |
| 17 | RESET | 0 | 0 | §5.6 |
| 24 | BOOTLOADER | 0 | 0 | §5.7 |

Any other id — including the reserved `1` — is an unknown command and answers
`<cmd>,<id>,1` (`INVALID_REQUEST`) with no success fields.

On failure every command responds `<cmd>,<id>,<result>` with no success fields
(except HANDSHAKE, which adds `proto` on `result=3`).

The ids shared/normalised with MOUNT (same semantic meaning) are `HANDSHAKE`
(0), the reserved CAPABILITIES slot (1), the `STATE` family anchor (2 — MOUNT's
single STATE and AMB's `STATE_DEVICE`), and `RESET` (17). All other ids are
device-specific and **may coincide numerically with MOUNT's ids without
conflict**: e.g. AMB's `STATE_ENVIRONMENT` (3) is id 3, which in MOUNT's catalog
is `CONFIG_GET` — the two are unrelated because each device is a separate port
and the gateway dispatches on `device_type`/`device_id`, never on the raw id
alone. AMB's `BOOTLOADER` (24) is beyond MOUNT's `0–20`; reserving id `1` keeps
a future AMB command from colliding with MOUNT's CAPABILITIES.

### 5.1 `2 STATE_DEVICE` (read)

Request: `2,<id>`

Response (success): `2,<id>,0,<health>,<sensor_health>,<reset_reason>,<boot_id>`

- `health` — §6.2 (`0` ok, `1` fault; a fault is any sensor absent or failing).
- `sensor_health` — §6.2 (same signal, kept for parity with the JSON protocol).
- `reset_reason` — §6.3 (the `esp_reset_reason()` category).
- `boot_id` — **decimal uint32**. Present so the gateway can detect a restart on
  every poll without re-handshaking (§13.5 — mandatory since this migration).

The JSON `faults` array is dropped: it is always empty and no consumer reads it.

### 5.2 `3 STATE_ENVIRONMENT` (read, ambient only)

Request: `3,<id>`

Response (success): `3,<id>,0,<error>,<dew_valid>,<ambient_c>,<humidity_pct>,<dew_point_c>`

- `error` — §6.4 (`0` ok, `1` SENSOR_ABSENT, `2` SENSOR_FAULT).
- `dew_valid` — `0`/`1`. `0` means the dew point is non-finite (humidity ≤ 0)
  while the ambient temperature and humidity themselves are valid.
- `ambient_c` — float, 2 decimals (°C). `humidity_pct` — float, 2 decimals (%).
  `dew_point_c` — float, 2 decimals (°C).

**Valid/invalid combinations** (the authoritative set; the serializer must only
emit these):

| `error` | `dew_valid` | Meaning | Valid numeric fields |
|---|---|---|---|
| 0 | 1 | healthy | ambient, humidity, dew |
| 0 | 0 | dew non-finite (humidity ≤ 0) | ambient, humidity |
| 1 | 0 | SENSOR_ABSENT | none (all padding) |
| 2 | 0 | SENSOR_FAULT | none (all padding) |

`error∈{1,2}` with `dew_valid=1` must never be emitted. When a field is
invalid it is emitted as the finite padding value `0.00` and MUST be ignored by
the consumer; a `0.00` is never a fabricated reading (the `error`/`dew_valid`
fields are authoritative, exactly as JSON `null` was).

The mirror fields (`mirror_c`, `mirror_ambient_delta_c`, `mirror_dew_margin_c`)
are always `null` today and are dropped: the mirror sensor lives in the fan
device and no AMB consumer reads them.

### 5.3 `4 STATE_VIBRATION` (read-and-reset)

Request: `4,<id>`

Response (success):

```
4,<id>,0,<error>,<valid>,<sample_rate_hz>,
  <rms_x>,<rms_y>,<rms_z>,<rms_total>,
  <accel_peak_x>,<accel_peak_y>,<accel_peak_z>,<accel_peak_total>,
  <vel_rms_x>,<vel_rms_y>,<vel_rms_z>,<vel_rms_total>,
  <vel_peak_x>,<vel_peak_y>,<vel_peak_z>,<vel_peak_total>,
  <iso_zone>
```

(20 success fields; the line breaks are only for readability.)

- `error` — §6.4. `valid` — `0`/`1`.
- `sample_rate_hz` — uint (`VIB_SAMPLE_RATE_HZ` = 100; padding `0` when invalid).
- `rms_*` / `accel_peak_*` — float, 3 decimals, **milli-g**.
- `vel_rms_*` / `vel_peak_*` — float, 3 decimals, **µm/s**.
- `iso_zone` — §6.5 (`0`=A … `3`=D; padding `0` when invalid).
- The read-and-reset semantics are the command's contract: each response reports
  the figures accumulated since the previous `STATE_VIBRATION`, then resets the
  accumulators. `*_peak_*` are latching maxima over that period.

**Valid/invalid combinations:**

| `error` | `valid` | Meaning | Valid numeric fields |
|---|---|---|---|
| 0 | 1 | healthy, samples accumulated | all |
| 0 | 0 | no samples since last read (not a fault) | none |
| 1 | 0 | SENSOR_ABSENT (disabled) | none |
| 2 | 0 | SENSOR_FAULT (present but failing) | none |

`error∈{1,2}` with `valid=1` must never be emitted. Invalid numeric fields are
emitted as finite padding and MUST be ignored.

The JSON `enabled` field is dropped (derived: `error=1` ⇔ disabled) and the
constant `processing:"since_last_read"` field is dropped (inherent to the
command). Per-axis fields are retained in full (§15-G).

### 5.4 `5 STATE_ORIENTATION` (read)

Request: `5,<id>`

Response (success): `5,<id>,0,<error>,<pitch_deg>,<roll_deg>,<ax_g>,<ay_g>,<az_g>`

- `error` — §6.4 (`0` ok, `1` SENSOR_ABSENT, `2` SENSOR_FAULT).
- `pitch_deg`/`roll_deg` — float, 2 decimals (degrees). `ax_g`/`ay_g`/`az_g` —
  float, 3 decimals (g, magnitude ~1).
- `error∈{1,2}` ⇒ all numeric fields are padding and MUST be ignored. The JSON
  `enabled` field is dropped (derived from `error=1`).

### 5.5 Exact examples (final catalog, arities programmatically verified)

Every field after `result` is a success field; `result` itself is `0` on a
successful STATE response even when the sensor is absent or faulted (the sensor
state is the `error` field, never the result code).

```
# HANDSHAKE (compatible):   0,1,2\n            →  0,1,0,2,1,amb,0.1.0,383890973\n
# HANDSHAKE (incompatible): 0,1,1\n            →  0,1,3,2\n
# STATE_DEVICE (healthy):   2,2\n              →  2,2,0,0,0,0,383890973\n
# STATE_ENVIRONMENT (ok):   3,3\n              →  3,3,0,0,1,18.42,55.10,9.31\n
# STATE_ENVIRONMENT (SENSOR_ABSENT): 3,4\n     →  3,4,0,1,0,0.00,0.00,0.00\n
# STATE_ENVIRONMENT (dew non-finite): 3,5\n    →  3,5,0,0,0,20.00,0.00,0.00\n
# STATE_VIBRATION (ok):     4,6\n              →  4,6,0,0,1,100,2.130,1.870,3.010,4.130,8.400,6.200,12.700,16.300,340.200,291.400,512.700,680.900,1240.500,980.100,2100.300,2600.800,0\n
# STATE_ORIENTATION (ok):   5,7\n              →  5,7,0,0,-20.70,41.41,-0.353,0.661,0.662\n
```

Field-order key (the place where `result`/`error`/`valid`/`dew_valid` were
previously confused): the response is always `<cmd>,<id>,<result>` and then, for
`STATE_ENVIRONMENT`, `<error>,<dew_valid>,…`; for `STATE_VIBRATION`,
`<error>,<valid>,<sample_rate_hz>,…`; for `STATE_ORIENTATION`,
`<error>,<pitch_deg>,…`. `SENSOR_ABSENT` is `error=1` with `result=0`.

### 5.6 `17 RESET`

Request: `17,<id>` — Response: `17,<id>,0` (then the firmware reboots ~200 ms
later, after the response is flushed). Mirrors MOUNT `17 RESET`; the delayed
reboot mechanism is identical. Not consumed by the gateway today (it is an
ops/manual command, as the JSON `action/device/restart` was); preserved per the
owner's instruction.

### 5.7 `24 BOOTLOADER`

Request: `24,<id>` — Response: `24,<id>,0` (then the firmware releases USB, sets
`RTC_CNTL_FORCE_DOWNLOAD_BOOT` and reboots ~200 ms later into ROM download mode
for button-less flashing). Preserves the current
`usb_cdc_prepare_download()` + `RTC_CNTL_FORCE_DOWNLOAD_BOOT` path unchanged;
only the trigger changes from `action/device/bootloader` (JSON) to this command.

---

## 6. Stable numeric enumerations

Wire-stable, independent of any internal C enum numbering.

### 6.1 device_type
`0` mount; `1` accessories. (MOUNT §6.1 currently marks `1` "reserved"; AMB
claims `1 = accessories` — approved §15-B, one-line cross-repo note.)

### 6.2 health / sensor_health
`0` ok, `1` fault.

### 6.3 reset_reason
`0` power_on, `1` software, `2` panic, `3` brownout, `4` watchdog, `5` usb,
`6` unknown.

### 6.4 sensor error (STATE `error` field)
`0` ok, `1` SENSOR_ABSENT, `2` SENSOR_FAULT.

### 6.5 iso_zone
`0` A, `1` B, `2` C, `3` D (ISO 10816-1 Class II velocity-RMS boundaries).

---

## 7. Request identity and idempotency

The MOUNT §7 rules apply, with one AMB extension. The cache is **indexed
exclusively by `id`**; once an id is found, the stored command and (empty)
argument vector are compared to the incoming ones.

**Ordering (validation and authorization precede replay and any side effect):**

1. Parse `cmd`/`id`; recover the uncorrelated sentinel `0,0,1` when either is
   unrecoverable.
2. Authorize: `HANDSHAKE_REQUIRED` (2) for a non-handshake command before a
   successful handshake.
3. Validate arity and each field's grammar/range → `INVALID_REQUEST` (1) on
   failure, with no side effect.
4. Collision check: a cached `id` under a different command → `INVALID_REQUEST`,
   with no side effect. **This check runs for every command, including
   side-effect-free reads** (a `STATE_DEVICE` whose `id` was used by a prior
   `STATE_VIBRATION` is rejected). Inherited from MOUNT's `proto_id_collides`.
5. Replay check: an identical `(id, cmd)` emits the recorded response.
6. Only then execute (and, for `STATE_VIBRATION`, consume the accumulators).

- Nonzero increasing uint32 ids, one request in flight, reconnect before wrap.
- Bounded eight-entry cache (`PROTO_SEEN_IDS = 8`). `id=0` disables idempotency.
- **Only `STATE_VIBRATION`, `RESET` and `BOOTLOADER` are recorded in the cache.**
  `HANDSHAKE`, `STATE_DEVICE`, `STATE_ENVIRONMENT` and `STATE_ORIENTATION` are
  never recorded (they have no side effect). The collision check nevertheless
  runs for every command, including those reads.
- No automatic retry of an ambiguous action/read after timeout, reconnect or
  reboot. The cache is cleared on actual teardown or reboot, **not** on a
  repeated or failed handshake (§4, §12).

**`STATE_VIBRATION` — capture, reset, serialize, record, transmit.**

Because the read consumes and resets the accumulators, it participates in the
cache with a full-response replay, in this exact order:

1. **Admit check first** (steps 1–5 above), before any side effect: on `REPLAY`
   emit the recorded payload verbatim (do **not** call `vibration_take_reading`);
   on `COLLISION` answer `INVALID_REQUEST` with the accumulators untouched.
2. **Capture + reset atomically**: `vibration_take_reading()` snapshots and
   resets the accumulators under the vibration mutex (one critical section).
3. **Serialize** the response line.
4. **Record** the payload in the cache slot, keyed by `id`, **before**
   transmission.
5. **Transmit** the payload + LF.

**Serialization failure after consumption (AMB09).** If step 3 fails — the
writer overflows, or a "valid" field is unexpectedly non-finite (§11) — the
accumulators have already been consumed. The handler must then **record
`INTERNAL` (4) for that id** by synthesising and storing the result-only payload
`4,<id>,4`, and transmit it. A retry with the same id then replays
`4,<id>,4` and cannot consume a second window. The consumer still receives a
response (never a dropped read, never a `nan`/`inf`). Because step 4 precedes
step 5, a transmission failure after a successful serialize likewise leaves the
payload cached, so a retry replays it **without re-consuming the accumulators**.
The cache does **not** guarantee the retry is delivered: a TX failure usually
means the link is down, in which case the retry fails too. A reboot between step
2 and step 4 loses the window (the cache is cleared on reboot and the session is
invalidated) — that window is simply gone. **No exactly-once or delivery
guarantee is made beyond the cache and session lifetime.** RESET/BOOTLOADER
replay their result-only payload; only `STATE_VIBRATION` stores a full telemetry
payload.

## 8. Result codes (common catalog)

One authoritative catalog. `0` = success. Human-readable text is never
transmitted; the gateway maps codes to Alpaca errors.

| Code | Name | Meaning | Scope |
|---|---|---|---|
| 0 | OK | success | common |
| 1 | INVALID_REQUEST | malformed line, wrong arity, non-numeric field, overflow, non-finite, unknown command, unknown enum, embedded NUL, malformed percent-escape, id collision | common |
| 2 | HANDSHAKE_REQUIRED | a non-handshake command before a successful handshake | common |
| 3 | INCOMPATIBLE_PROTOCOL | handshake version mismatch | common |
| 4 | INTERNAL | operation could not be performed (reboot timer unavailable, or a response that could not be serialised) | common — new; first used by AMB |
| 10–23 | — | MOUNT domain codes (TIME_NOT_SYNCED … GUIDE_RATE_TOO_HIGH) | MOUNT only, never emitted by AMB |

`4 INTERNAL` is verified free in the implemented MOUNT catalog (which defines
only `0–3` and `10–23`); it is proposed as a **common** code and must be added
to MOUNT's catalog as reserved. Codes `10–23` are MOUNT-specific and are not
reassigned. Sensor absence/fault are **not** result codes — they are `error`
fields inside a successful STATE response (§5.2–§5.4).

Unrecoverable `cmd`/`id` (MOUNT §8 + E182): a bad line with a recoverable
`cmd`/`id` answers `<cmd>,<id>,1`; an unrecoverable `cmd` or `id` answers the
uncorrelated sentinel `0,0,1`.

## 9. Maximum line size, exact message maxima, cache memory

`PROTO_MAX_LINE = 512` bytes payload cap, excluding the terminating LF, an
optional CR, and the terminating C NUL. Same cap both directions. Serialization
refuses (never emits) a truncated or over-long response. The static RX buffer
and the response buffer are the same as MOUNT (`512 + 1` / `512 + 3`).

**Real bounds, derived from the existing DSP equations (no clamp, no DSP
change).** The high-pass and the velocity integrator are first-order IIRs
(`vibration.c` `process_axis`):

```
hp[n]  = α·hp[n−1] + α·(a[n] − a[n−1])        α = VIB_HP_ALPHA = RC/(RC+DT)
vel[n] = (1 − DT/τ)·vel[n−1] + DT·hp[n]       τ = VIB_VEL_TAU_S = 1 s
```

with `RC = 1/(2π·VIB_HP_CUTOFF_HZ)`, `DT = 1/VIB_SAMPLE_RATE_HZ`, and the input
`a = raw_g · g0` (`g0 = 9.80665`) bounded by the ADXL345 ±2 g range
(`DATA_FORMAT=0x00`, `ADXL345_LSB_PER_G=256`), so `|a| ≤ 2·g0 = 19.6133 m/s²`.

- **High-pass bound.** The impulse response of `hp` is
  `h[0] = α`, `h[k] = −(1−α)·α^k` (k ≥ 1), whose ℓ1 norm is `2α ≈ 1.522`. The
  BIBO bound is therefore `|hp| ≤ 2α·(2·g0) ≈ 1.522·19.6133 = 29.85 m/s²`. The
  startup seeding (`s_hp_in_* = a`, `s_hp_out_* = 0` on the first sample) removes
  the DC step and never exceeds this bound.
- **Velocity bound.** The velocity integrator's ℓ1 norm is
  `DT/(1−(1−DT/τ)) = τ = 1 s`, so `|vel| ≤ 29.85 m/s` per axis; the vector norm
  is `≤ √3·29.85 = 51.70 m/s`.
- **Vector magnitudes.** `rms_*`/`accel_peak_*` per axis ≤ 29.85 m/s² · 101.97
  (m/s²→milli-g) ≈ **3044 milli-g**; totals ≤ √3·3044 ≈ **5272 milli-g**.
  `vel_rms_*`/`vel_peak_*` per axis ≤ 2.985e7 µm/s; totals ≤ 5.170e7 µm/s.

| Quantity | Conservative bound | Code source |
|---|---|---|
| `\|hp\|` per axis | 29.85 m/s² (2α·2g) | `process_axis`, `VIB_HP_ALPHA` |
| `\|vel\|` per axis | 29.85 m/s | `process_axis`, `VIB_VEL_TAU_S` |
| accel vector norm | 51.70 m/s² | per-axis × √3 |
| milli-g per axis / total | 3044 / 5272 | `MS2_TO_MG` |
| velocity per axis / total | 2.985e7 / 5.170e7 µm/s | × 1e6 |
| ambient / humidity | −45…+130 °C / 0…100 % | `sht31_read.c` |
| dew point | ≈ −112…+130 °C | `environment.c` Magnus |
| pitch/roll | [−90, +90] | `atan2f` |
| gravity `ax/ay/az` | [−2.0, +1.996] | raw/256, ±2 g |

**Field widths (serializer `%.*f`, `%lu`):**

| Component | Max bytes |
|---|---|
| `cmd` | 2 (`24`) |
| `id`, `boot_id` (u32 decimal) | 10 |
| `result`, enums, booleans | 1 |
| `sample_rate_hz` | 3 (`100`) |
| `ambient_c`, `humidity_pct` | 6 |
| `dew_point_c` | 7 (`-112.17`) |
| `rms_*`, `accel_peak_*` (milli-g) | 8 (`5271.966`) |
| `vel_rms_*`, `vel_peak_*` (µm/s) | 12 (`51700327.349`) |
| `pitch_deg`, `roll_deg` | 6 |
| `ax_g`, `ay_g`, `az_g` | 6 (`-2.000`) |

**Exact maxima per message** (`id` at 10 digits). Two lengths are distinguished:
the **payload** — the line content without the terminating LF, bounded by
`PROTO_MAX_LINE = 512` — and the **transmitted length** — payload + 1 LF (the
only terminator; CR is never emitted). The table lists the transmitted length
(payload = transmitted − 1):

| Message | Transmitted (payload + LF) | Typical |
|---|---|---|
| HANDSHAKE | 40 (actual) / 176 (grammar, worst-case percent-encoding) | ~40 |
| STATE_DEVICE | 32 | ~25 |
| STATE_ENVIRONMENT | 41 | ~30 |
| STATE_VIBRATION | **201** | ~150 |
| STATE_ORIENTATION | 52 | ~40 |
| RESET / BOOTLOADER | 16 | 16 |

The handshake grammar bound (176 B) assumes the `device_id` (≤ 16 decoded →
48 encoded) and `firmware_version` (≤ 32 decoded → 96 encoded) text fields are
percent-encoded at 3×; the actual values `amb` and `0.1.0` need no encoding, so
the actual size is 40 B. Typical telemetry is roughly half the maxima (ambient/
humidity/velocity in the single-digit ranges); maxima are the worst legal values.
The corrected AMB16 bounds raise the *values* the milli-g and velocity fields can
hold (3044→5272 milli-g, 29.85→51.70 m/s) but do **not** change their byte widths
(8 and 12), so the per-message maxima above are unchanged.

**Idempotency cache memory (AMB12).** 8 slots; each slot stores the **payload
only** — the serialized line **without LF and without a NUL terminator** — plus
its length and identity:

```
{ id: u32 (4), cmd: u32 (4), result: u8 (1), resp_len: u16 (2), resp: char[PROTO_MAX_LINE] (512) }
```

`result` is followed by one byte of alignment padding before `resp_len`, so
`sizeof(proto_seen_slot_t) == 524` (523 field bytes + 1 pad).

`resp` is sized to `PROTO_MAX_LINE` (512) — the exact admission bound of the
serializer — so **any response the serializer admits (payload ≤ 512) fits in a
slot**, for every command, by construction. The LF is re-added by the send path
on replay and is never stored; the NUL terminator is never stored. `result`
records the result code; on a serialization failure the slot stores
`result = INTERNAL` with `resp` holding the synthesised `4,<id>,4` payload, so
`resp` is always a complete, replayable line. Total static ≈ 8 × 524 = **4192
bytes**. The eight entries are kept at full capacity — no premature reduction to
a smaller per-slot bound.

**AMB31 (mandatory P2 requirement).** Because `resp` is stored **without a NUL
terminator**, the replay path in P2 must transmit it using its explicit length
(`resp_len`), never `strlen`, which would read past an unterminated buffer.

## 10. Parser and serialization (identical to MOUNT §10)

### 10.1 Line grammar and framing
Identical to MOUNT §10.1: comma-separated fields, LF termination, CRLF
tolerated, embedded NUL rejected, incremental line assembly across CDC reads (a
read is never a message boundary), over-long lines consumed and rejected,
partial lines idle past `PROTO_RX_STUCK_US` (1 s) abandoned — the remainder is
discarded up to the next LF or a real session teardown.

### 10.2 Numeric grammar
Identical to MOUNT §10.2: unsigned `[0-9]+`, signed `-?[0-9]+`, float
`-?[0-9]+(\.[0-9]+)?` (no `+`, no exponent, locale-independent `.`), full
consumption, overflow and `isfinite` checks, boolean `0`/`1`, enum integer with
range check, `PROTO_CSV_MAX_NUM = 24`. Validation order: exact field count, then
each field's grammar, then its range; a failure stops and returns the
corresponding result with no partial side effect.

### 10.3 Percent-encoding
Identical to MOUNT §10.3 (`device_id`, `firmware_version`; neither needs
escaping). Reserved escapes `%2C` `%25` `%0A` `%0D`.

### 10.4 Framing-failed line correlation (E182)
A line that failed framing (NUL / bad CR / over-long) or was abandoned by the
idle timeout is never routed to a handler. `cmd`/`id` are recovered for
correlation **only when both fields are complete** in the buffered prefix (a
field is complete only when a comma follows it: `cmd` at ≥ 2 fields, `id` at
≥ 3 fields) **and** both parse as `u32`; otherwise the uncorrelated sentinel
`0,0,1` is answered. A framing-failed HANDSHAKE (cmd identifiable as `0`) also
revokes authorization.

## 11. Numeric precision and non-finite handling

Wire precision is a serialization choice, unchanged from the JSON protocol:

| Field | Precision |
|---|---|
| `boot_id`, `sample_rate_hz`, enums, booleans | integer |
| `ambient_c`, `humidity_pct`, `dew_point_c` | 2 decimals |
| `pitch_deg`, `roll_deg` | 2 decimals |
| `rms_*`, `accel_peak_*`, `vel_rms_*`, `vel_peak_*` | 3 decimals |
| `ax_g`, `ay_g`, `az_g` | 3 decimals |

Units are unchanged: °C, %, milli-g, µm/s, degrees, g.

**Non-finite measurements (AMB13).** Every telemetry float is gated on its
validity flag before serialization, so a known-invalid field is emitted as a
finite padding value, never as the raw non-finite float:

- `dew_point_c` is the only field whose computation can legitimately be
  non-finite (`dew_point_c()` returns `NAN` when humidity ≤ 0); it is gated by
  `dew_valid`, and reaches the writer only when finite.
- `ambient_c`, `humidity_pct` (SHT31 linear conversion) and the vibration RMS/
  peak and velocity fields (sqrt of non-negative sums, `fabs` of bounded
  integrator values, `atan2f`/gravity low-pass) are finite by construction under
  the §9 bounds. `iso_zone` is an enum, `health`/`sensor_health`/`reset_reason`
  are enums, and `boot_id`/`sample_rate_hz` are integers — none can be
  non-finite.

If a "valid" field nonetheless produces a non-finite value (an unexpected
overflow or a future sensor change), the serializer treats it the same as
overflow: it refuses to emit the line, and the handler falls into the
serialization-failure path (§7) — recording `INTERNAL` for idempotent commands
and answering `<cmd>,<id>,4`. **A response is never dropped and a `nan`/`inf`
never reaches the wire**; the gateway always receives either a valid reading or
an explicit `INTERNAL`. Padding values (invalid `error`/`valid`/`dew_valid`) are
mapped to nil pointers by the gateway and never surface to Web/Alpaca as a
measurement.

## 12. Session lifecycle and recovery (identical to MOUNT §12)

The firmware keeps a per-session `handshake_done` flag, cleared when the USB
link drops. The gateway opens the port and sends `HANDSHAKE` as its first
command.

- Partial/idle lines dropped after the 1 s stuck window; oversized lines
  rejected; multiple lines in one read / fragmented reads drained incrementally.
- **Disconnect** clears the idempotency cache, drops any partial line, and sets
  `handshake_done = false`. **Reconnect** requires a fresh handshake; any other
  command first answers `HANDSHAKE_REQUIRED` (2).
- **Failed/incompatible/identifiable-malformed HANDSHAKE** revokes authorization
  (`handshake_done = false`) **without** clearing the cache (§4, E168).
- **Firmware reset** clears all RAM state (cache, `handshake_done`); the gateway
  detects the new `boot_id` (§5.1) and invalidates its state.
- Stale pending responses are not replayed on the next session.
- The gateway invalidates its session on `HANDSHAKE_REQUIRED`, on disconnect, or
  on a changed `boot_id`, and requires a new handshake before restoring
  Alpaca `Connected` (MOUNT E162/E166).

## 13. Migration strategy

### 13.1 Firmware (`amb_firmware`)
Replace the JSON `proto_dispatch`/`proto_frame`/`proto_json` with the CSV line
parser + CSV serialiser (mirroring MOUNT's `proto_line.c`/`proto_csv.c`), add
the §5 handlers, the handshake and the idempotency cache (with the
`STATE_VIBRATION` response-replay slot and the §7 serialization-failure path),
remove the JSON parser and length framing. Sensor, DSP, LED and bootloader code
is untouched.

### 13.2 Gateway (`mount_panel`)
Add **one** CSV line-framing path to `internal/proto` (the shared transport)
— the same path the mount migration requires and which does not exist yet — and
reuse it for both `mountproto` and the new `internal/ambproto`. Switch
`internal/amb` from `eafproto` to `ambproto`; keep `internal/eafproto` for
EAF/FAN unchanged. The `ambproto` client decodes the fixed-arity CSV fields,
maps `error`/`valid`/`dew_valid` to nil pointer fields (so padding never reaches
Web/Alpaca as a measurement), and maps result codes to Alpaca errors.

### 13.3 Deterministic detection and recovery during JSON/CSV coexistence (AMB10, AMB18, AMB19)

The two framings do **not** self-synchronise with each other, and the idle
timeout does **not** cleanly reset a parser — so detection must not rely on it.

**Residual-byte audit (facts).**

- **CSV probe → JSON parser.** The JSON length-prefix scanner (both the gateway
  `frameScanner` and the accessory firmware framer) drops **one byte** on a bogus
  length and stops when fewer than four bytes remain, so a CSV line — printable
  ASCII, whose every 4-byte window forms a little-endian length far above
  `PROTO_MAX_FRAME` (2048) — is consumed as a sequence of bogus prefixes and
  leaves **up to three residual bytes** in the buffer. It does **not** leave the
  buffer empty, and it does **not** enter a stuck frame (no 4-byte window forms a
  plausible length), but the residual lingers and is prepended to the next read.
- **JSON probe → CSV parser.** A JSON frame (`[u32 LE][{…}]`) has **no LF** for
  the identity/capabilities probes in use. The CSV line parser buffers it as an
  incomplete line (no LF, no framing error, `< PROTO_MAX_LINE`), and after the
  1 s idle window the next `proto_feed` abandons it by entering
  **discard-until-LF**. That discard state then swallows the **next
  LF-terminated line** — a subsequent CSV HANDSHAKE is consumed as the
  "terminator" of the abandoned JSON line and is lost.

**Teardown, not timeout (AMB18).** The only clean reset is a **close/reopen
(DTR transition)**, which the firmware already wires: DTR assertion calls
`proto_frame_reset` (full line-parser reset, clearing any partial line and the
discard state) and DTR deassertion calls `proto_session_reset` (handshake
revoked + idempotency cache cleared); the gateway creates a fresh `Client` (and
fresh `frameScanner`) on each open. This must be validated on real CDC hardware,
because the idle timeout only abandons a partial line — it is **not** a teardown.

**Detection outcomes (AMB19).** A CSV HANDSHAKE probe on a freshly opened port
yields exactly one of:

1. **Compatible CSV response** (`0,<id>,0,…`) with `device_type`/`device_id`
   matching the sought device ⇒ identified — CSV.
2. **CSV response, wrong identity** — a well-formed CSV HANDSHAKE response whose
   `device_type`/`device_id` do not match (e.g. the mount answering an AMB scan)
   ⇒ the port is unambiguously a CSV device of another kind; **skip it, never
   probe JSON.**
3. **Incompatible version** (`0,<id>,3,<proto>`) ⇒ unambiguously a CSV device at
   a different protocol version; **never probe JSON**; report the mismatch.
4. **No evidence of CSV** — no correlated CSV response within the handshake
   timeout ⇒ the port may be a JSON device or an unresponsive CSV device; only
   in this case is a JSON probe attempted.

**Deterministic sequence:** the gateway detector opens each candidate port (one
framing per open) and sends a CSV HANDSHAKE. Outcomes 1–3 are unambiguously CSV
and are never followed by a JSON probe. On outcome 4 it **closes the port (DTR
deassertion) and reopens it (DTR assertion)** before sending a JSON capabilities
probe for EAF/FAN; if that does not match, it closes and moves on. Every framing
switch on a port is separated by a close+reopen. No probe carries a device state
change. Detection scans are serialised under the existing `proto.DetectMu`, each
port is claimed atomically via `proto.ClaimPort` and released on a non-match, so
detectors neither deadlock nor corrupt a port owned by another.

**Tests:** consecutive probes in both directions — CSV→JSON→CSV and
JSON→CSV→JSON — must recover to a clean handshake on the final framing; a JSON
probe followed by a CSV HANDSHAKE must not lose the handshake (the close+reopen
on outcome 4 guarantees this); and a wrong-identity or incompatible CSV response
must never trigger a JSON probe.

### 13.4 Flashing procedure (`scripts/flash.py`, `scripts/enter_download.py`)

The script must, in order:

1. Open the port and send CSV `HANDSHAKE` `0,<id>,2`.
2. Validate the correlated response for **protocol authorization and correlation
   only**: `cmd=0`, `id` matches, `result=0` (`result=3` = incompatible protocol).
   **Identity, device-type, firmware-identity and firmware-version fields are
   deliberately not validated** — the operator selects the board and firmware, and
   flashing must not enforce product identity or compatibility (owner rule).  A
   response that fails correlation or authorization is a **refusal** — abort
   without flashing.
3. Send `BOOTLOADER` `24,<id2>` with a fresh nonzero id.
4. On a **correlated** response, validate `cmd=24`, `id` matches, arity (3
   fields), numeric grammar, then:
   - `result=0` ⇒ accepted — proceed to ROM detection.
   - `result≠0` ⇒ **explicit rejection** — abort, report the code, do **not**
     flash.
   - a malformed response (wrong arity / non-numeric result) ⇒ **ambiguous** —
     proceed to ROM detection.
5. On **no correlated response** (timeout or USB disappearance — an **ambiguous**
   result, since the device may already be rebooting) — do **not** re-send
   BOOTLOADER; proceed directly to ROM detection.
6. Wait for the port to disappear and the ROM port to enumerate; identify the ROM
   port safely exactly as today (reject when more than one port appears; probe
   with `--before no-reset`, `--no-stub`, `--connect-attempts 1`; never guess),
   then flash.

**First CSV update (one-time).** A board running the pre-migration JSON firmware
cannot answer the CSV HANDSHAKE. The **first** CSV build is flashed with the
pre-migration checkpoint's JSON script (which sends `action/device/bootloader`);
from then on the board speaks CSV and every subsequent flash uses this CSV
script. No single script implements both protocols, and the firmware never
contains both — there is no dual protocol.

`scripts/test_flash.py` asserts the CSV frame, the correlation/authorization-only
HANDSHAKE validation (identity/firmware ignored), and the BOOTLOADER outcomes
(accepted / explicit rejection / ambiguous).

### 13.5 Gateway restart detection and stored-state invalidation (H, AMB15)

`internal/amb` polls `STATE_DEVICE` on its status/read cycle and compares
`boot_id`. A changed `boot_id` invalidates the session and all stored state and
requires a new HANDSHAKE before Alpaca `Connected` is restored. **The vibration
history is cleared on this path via the existing `disconnect` flow** — the
current `disconnect()` already sets `history = nil`, and a `boot_id` change is
caused exclusively by a reboot, which necessarily drops the USB link and triggers
that same `disconnect`. Clearing the history on `boot_id` change therefore
**preserves current functional behaviour**; it is not a new functional change
and requires no separate approval. Stale measurements are discarded and never
surfaced to Web/Alpaca.

**AMB39 (mandatory P3 requirement).** Audit the concurrency between the CDC RX
task (which executes commands and populates the idempotency cache) and the
TinyUSB DTR callback (which tears down the session). A command from a previous
session that is still executing after a teardown must not repopulate the cache
or transmit a response into the new session. Compare against MOUNT's real
solution first and reuse it; do not redesign the transport during P2.

### 13.6 External interfaces unchanged
The Alpaca REST and web JSON interfaces are unchanged; only the internal USB
wire protocol changes. `alpaca_amb`, `alpaca_eaf` (focuser temperature),
`alpaca_fan` (switch temperature) and `ui` keep their calls into `internal/amb`;
only the `amb` → `ambproto` boundary changes.

## 14. Validation plan

### 14.1 Firmware C host unit tests (new, mirroring MOUNT `test/proto_unit`)
A host C suite (no ESP-IDF, no hardware) with the same split as MOUNT:
pure core (`proto_line` framing + `proto_csv` parse/serialise) and real dispatch
over the proto layer with stubbed sensors/ESP.

- Framing: CRLF, embedded NUL, bad CR, over-long, fragmented/coalesced lines,
  idle abandon, and **foreign-probe recovery** (a JSON frame followed by a CSV
  HANDSHAKE must not lose the handshake after a teardown reset).
- Parser: numeric grammar, overflow, non-finite, enum range, percent-escape,
  field-count and validation order.
- Dispatch: handshake (compatible/incompatible/arity/malformed/unrecoverable-
  cmd does **not** revoke), `HANDSHAKE_REQUIRED`, every §5 command success and
  rejection, unknown command, reserved id `1`, id collision.
- Idempotency: replay, collision before side effect, **validation/authorization
  precede replay**, cache cleared on teardown not on failed handshake, and
  **replay survives an invalid HANDSHAKE followed by a valid one** (the cache is
  preserved across both).
- **STATE_VIBRATION:** exact replay, single consumption, lost TX after
  accumulator reset, **serialization failure after consumption records INTERNAL
  and a retry replays it without re-consuming**, collision without consuming a
  window.
- **Literal wire vectors** for every command and applicable result code, and
  **exact-maximum** vectors (each field at its §9 worst width) asserting the
  serialized length against the §9 maxima.
- Non-finite: a stubbed non-finite "valid" field yields `INTERNAL`, never a
  `nan`/`inf` line, never a dropped response.

Preserve the existing `scripts/test_runtime.py` regressions (vibration DSP, USB
TX, ADXL345 driver) unchanged — they exercise non-protocol code and must keep
passing.

### 14.2 Gateway Go unit tests (mandatory)
Reuse the existing `fakePort`/`scriptedPort` patterns and the
`go.bug.st/serial.Port` interface; no mocking framework, no DI rework, no
firmware emulator, no coverage targets. Run **`go test ./internal/...`** and
**`go test -race ./internal/...`**.

- **Transport CSV framing** — a `Read` is never a message boundary; several
  lines in one read; the exact `PROTO_MAX_LINE` boundary; over-long lines
  rejected; resync to the next LF; embedded NUL / stray CR / bad numeric field
  rejected; a short write (`n < len`, `err == nil`) is a transport failure,
  never silently accepted; duplicate/stale responses dropped without blocking;
  correlation keyed on **both** `cmd` and `id`; concurrent callers serialised
  with correct id allocation; timeout, context cancellation, disconnect and
  blocked-write interruption surface as distinct transport errors, never as a
  fabricated device response.
- **Detection/coexistence** — a CSV probe followed by a JSON probe and back
  (both directions) recovers to a clean handshake; a JSON probe does not eat a
  subsequent CSV HANDSHAKE (close+reopen between framings).
- **Wire contract** — table-driven tests for every §5 command with literal
  expected wire bytes (never the production encoder); fixed arity, field order,
  types, ranges, enums, precision, result codes, `error`/`valid`/`dew_valid`
  combinations → nil mapping; `INTERNAL` from a serialization failure.
- **Session lifecycle** — handshake success; `INCOMPATIBLE_PROTOCOL`; wrong
  `device_type`/`device_id`; `HANDSHAKE_REQUIRED`; disconnect/reconnect; changed
  `boot_id` invalidates state (including the vibration history) and requires a
  new handshake; stale pending response discarded; no automatic retry of
  ambiguous requests.
- **Shared-transport regressions** — the single CSV path is exercised against the
  MOUNT contract (`mountproto`), the AMB contract (`ambproto`) and the JSON
  accessory contract (`eafproto` for EAF/FAN); MOUNT/EAF/FAN must pass unchanged
  and the CSV/JSON paths must not interfere.
- **Detection outcomes** — a wrong-identity CSV response and an incompatible
  CSV version must never trigger a JSON probe; a foreign probe must not lose the
  next handshake (close/reopen between framings).

### 14.3 CDC on-hardware tests (new) and flashing
A small pytest CDC suite (mirroring MOUNT `test/proto`) driving the real AMB
over `/dev/cu.usbmodem*`: handshake + every §5 command, malformed/fragmented/
oversized lines, reconnect, RESET (reboot + new `boot_id`), foreign-probe
recovery, **DTR close/reopen validation** (a reopen must produce the DTR
deassert/assert transitions that reset framing and session: a fresh handshake is
required after reopen, and any partial line or discard-until-LF state is
cleared), and the flashing workflow via `scripts/flash.py` (HANDSHAKE →
BOOTLOADER → ROM → flash, with the three BOOTLOADER outcomes exercised). No
HOME-safety rules apply (AMB has no motion). **Physical tests and flashing
require owner authorization.**

## 15. Approved decisions (resolved, not to be reopened)

1. **Versioning (A)** — CSV `proto=2`, common to MOUNT and AMB. During the
   transition, JSON and CSV are distinguished by framing family, not by the
   version number.
2. **Device identity (B)** — `device_type=1` = accessories; `device_id="amb"`.
3. **CAPABILITIES (C)** — the command is eliminated. The handshake provides
   identity and the STATE commands report sensor state.
4. **STATE (D)** — four independent fixed-arity commands (`STATE_DEVICE`,
   `STATE_ENVIRONMENT`, `STATE_VIBRATION`, `STATE_ORIENTATION`).
5. **Idempotency (E)** — `STATE_VIBRATION` joins the eight-entry cache and
   stores the full response for replay without re-consuming the accumulators.
6. **Unused surface (F)** — CONFIG mock, SESSION_OPEN, HEARTBEAT, `faults` and
   redundant fields with verified-absent consumers are removed.
7. **Vibration (G)** — all per-axis and total values are retained; no functional
   reduction.
8. **Boot identity (H)** — `boot_id` is kept in `STATE_DEVICE`; gateway restart
   detection is mandatory since this migration.
9. **Firmware version (I)** — `"0.1.0"`, and its current source, are preserved.

## 16. Acceptance and reporting

Build the AMB firmware; run the host C proto suite and `scripts/test_runtime.py`;
build and test `mount_panel` (`go test ./internal/...` and
`go test -race ./internal/...`, plus the full suite and both project builds);
run the CDC suite on hardware and the flashing workflow end-to-end. Report exact
results and commands per repository, measure message lengths and buffer/cache
reductions, and confirm no sensor/sampling/unit/precision/functional change. No
commit or flash without owner authorization.

Update this specification in place after owner decisions; consolidate permanent
decisions in `README.md`/`CLAUDE.md` without duplicating the wire catalog, and
remove temporary audit notes only after consolidation.
