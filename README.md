# amb_firmware

Ambient temperature, humidity and vibration sensor module for a Newtonian
telescope, built on the ESP32-S3. It is a sensor module only — no motors, no 12 V
load, no buttons.

## Overview

Reads the ambient temperature and relative humidity (SHT31-D) and the telescope
vibration (ADXL345), and reports them over USB CDC-ACM using the CSV PROTO01
protocol. The dew point is computed from the ambient readings. The Go gateway
(`mount_panel`) consumes this link.

## Features

- Ambient temperature and relative humidity (SHT31-D over I2C).
- Dew point (computed).
- Vibration (ADXL345 over I2C, 100 Hz): acceleration RMS/peak (milli-g) and
  velocity RMS/peak (µm/s), with an ISO 10816-1 zone.
- Onboard RGB status LED (green when healthy, green beacon on a sensor fault).

## Requirements

- ESP-IDF v6.0.1 (`~/.espressif/v6.0.1/esp-idf`).
- A C11 compiler (`cc`) for the host test suites.
- Python 3 with `pyserial` (bundled with ESP-IDF) for the flashing workflow.

## Build

```
. ~/.espressif/v6.0.1/esp-idf/export.sh
idf.py build
```

## Flash

Connect exactly one ESP32-S3, then run:

```
make flash             # build, request bootloader, verify ROM, then flash
make flash-download    # build and flash a board already in ROM download mode
make enter-flash       # enter and verify download mode without flashing
```

Pass `PORT=/dev/cu.usbmodem...` when more than one device is present. The flashing
workflow does not validate device or firmware identity — the operator selects the
board and firmware.

## Tests

```
make -C test/proto_unit test          # host CSV protocol unit tests
python3 scripts/test_runtime.py       # host sensor/USB runtime regression
python3 -B scripts/test_flash.py      # flashing workflow tests
```

## Documentation

- [CLAUDE.md](CLAUDE.md) — project rules and development guidelines.
- [docs/PROTO01_SPECIFICATION.md](docs/PROTO01_SPECIFICATION.md) — CSV wire protocol.
- [BOARD.md](BOARD.md) — reference board and pinout.
- [docs/AUDIT_FINDINGS.md](docs/AUDIT_FINDINGS.md) — audit history and pending hardware validation.
