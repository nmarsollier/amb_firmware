#!/usr/bin/env python3
"""Build first, handshake, request download mode, confirm the ROM, then flash.

The board speaks the CSV PROTO01 protocol (docs/PROTO01_SPECIFICATION.md): a
HANDSHAKE (`0,1,2`) authorizes the protocol (result) and correlates the response
(id), then a BOOTLOADER (`24,2`) triggers the deferred reboot into ROM download
mode.  Identity and firmware fields are not validated (owner rule): the operator
selects the board and firmware.
"""
import argparse
import glob
import os
import subprocess
import sys
import time

import serial

PROTO_CSV_MAX_NUM = 24
PROTO_MAX_LINE = 512


class FlashError(Exception):
    pass


def list_ports():
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def pick_port(explicit=None):
    if explicit:
        return explicit
    ports = list_ports()
    if len(ports) != 1:
        raise FlashError("expected one USB serial port; found %s. Use PORT explicitly."
                         % (", ".join(ports) or "none"))
    return ports[0]


def read_csv_line(connection, deadline):
    """Read one LF-terminated CSV line before `deadline`; return the decoded payload.

    Enforces the PROTO01 framing grammar (§10.1): LF terminates a line; a single
    CR immediately before LF is discarded (CRLF); any other CR, an embedded NUL,
    or a payload longer than PROTO_MAX_LINE is a framing error (ValueError).  The
    payload is decoded as strict UTF-8 — no ASCII replacement.
    """
    data = bytearray()
    pending_cr = False
    while time.monotonic() < deadline:
        chunk = connection.read(1)
        if not chunk:
            continue
        b = chunk[0]
        if b == 0x0A:  # LF
            return bytes(data).decode("utf-8")
        if pending_cr:
            raise ValueError("CR not followed by LF")
        if b == 0x0D:  # CR — await LF
            pending_cr = True
            continue
        if b == 0x00:
            raise ValueError("embedded NUL in response line")
        if len(data) >= PROTO_MAX_LINE:
            raise ValueError("response line exceeds %d bytes" % PROTO_MAX_LINE)
        data.append(b)
    raise TimeoutError("no complete CSV response")


def _try_u32(field):
    """Return the unsigned value, or None when `field` is not a valid u32."""
    if not field or len(field) > PROTO_CSV_MAX_NUM or not field.isascii() or not field.isdigit():
        return None
    value = int(field)
    return value if value <= 0xFFFFFFFF else None


def _u32(field, what):
    """Validate an unsigned decimal field: ASCII `[0-9]+`, ≤ PROTO_CSV_MAX_NUM chars, u32 range."""
    value = _try_u32(field)
    if value is None:
        raise FlashError("%s is not a u32: %r" % (what, field))
    return value


def _cmd_id(line):
    """Recover (cmd, id) if the first two fields parse as u32, else (None, None)."""
    fields = line.split(",")
    if len(fields) < 2:
        return None, None
    try:
        return _u32(fields[0], "cmd"), _u32(fields[1], "id")
    except FlashError:
        return None, None


def validate_handshake(line, expected_id):
    """Validate a correlated HANDSHAKE response for protocol authorization.

    Only response correlation (cmd/id) and protocol authorization (result) are
    checked.  Identity, device-type and firmware fields are deliberately not
    validated — flashing must not enforce product identity or compatibility.
    """
    fields = line.split(",")
    if len(fields) < 3:
        raise FlashError("handshake response malformed: arity %d" % len(fields))
    cmd = _u32(fields[0], "handshake cmd")
    rid = _u32(fields[1], "handshake id")
    result = _u32(fields[2], "handshake result")

    if cmd != 0 or rid != expected_id:
        raise FlashError("handshake mismatch: correlation")
    if result != 0:
        raise FlashError("handshake rejected: result=%d" % result)


def validate_bootloader(line, expected_id):
    """Validate the result of a correlated BOOTLOADER response (spec §13.4 step 4).

    A well-formed nonzero result is an explicit rejection (FlashError → abort).
    A malformed response — wrong arity or a non-u32 result — is an ambiguous
    outcome (ValueError → the caller proceeds to ROM verification without
    re-sending BOOTLOADER).  Correlation (cmd/id) is established by the caller.
    """
    fields = line.split(",")
    if len(fields) != 3:
        raise ValueError("bootloader response malformed: arity %d (want 3)" % len(fields))
    result = _try_u32(fields[2])
    if result is None:
        raise ValueError("bootloader response malformed: result %r" % fields[2])
    if result != 0:
        raise FlashError("bootloader rejected: result=%d" % result)


def _expect(connection, deadline, expected_cmd, expected_id, validate):
    """Read lines until the correlated response arrives, then validate it.

    Unrelated or stale lines (different cmd/id, or an unrecoverable cmd/id) are
    ignored until the deadline.  A correlated line is validated: `validate`
    raises FlashError for an explicit rejection/mismatch (abort) and ValueError
    for a malformed response (ambiguous).  A timeout (no correlated line) raises
    TimeoutError — the caller treats it as an ambiguous result.
    """
    while True:
        line = read_csv_line(connection, deadline)
        cmd, rid = _cmd_id(line)
        if cmd == expected_cmd and rid == expected_id:
            validate(line, expected_id)
            return
        # else: unrelated/stale → ignore


def send_bootloader(port):
    """HANDSHAKE then BOOTLOADER; raise on mismatch/rejection, return on accept.

    An ambiguous transport failure (no correlated line) raises TimeoutError, and
    the caller proceeds to ROM detection without re-sending the action.
    """
    with serial.Serial(port, baudrate=115200, timeout=0.1,
                       write_timeout=2, exclusive=True) as connection:
        connection.reset_input_buffer()

        handshake = "0,1,2\n"
        if connection.write(handshake.encode()) != len(handshake):
            raise FlashError("incomplete handshake write")
        _expect(connection, time.monotonic() + 2, 0, 1, validate_handshake)

        bootloader = "24,2\n"
        if connection.write(bootloader.encode()) != len(bootloader):
            # A short write is an ambiguous transport outcome: the command may
            # have been partially received and the device may be rebooting.
            # Proceed to ROM verification without re-sending BOOTLOADER.
            raise TimeoutError("incomplete bootloader write")
        _expect(connection, time.monotonic() + 2, 24, 2, validate_bootloader)

        print("bootloader command accepted", flush=True)


def probe_rom(port, timeout):
    # No reset and no RAM stub: only synchronize with the ROM and read its MAC.
    result = subprocess.run(
        [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", port,
         "--before", "no-reset", "--after", "no-reset", "--no-stub",
         "--connect-attempts", "1", "read-mac"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout)
    return result.returncode == 0, result.stdout.strip()


def wait_for_rom(original, timeout=15):
    deadline = time.monotonic() + timeout
    last_error = "no USB serial port available"
    while time.monotonic() < deadline:
        ports = list_ports()
        if len(ports) > 1:
            raise FlashError("multiple USB serial ports appeared; refusing to guess")
        # An explicit path may use a different device naming scheme.
        port = ports[0] if ports else (original if os.path.exists(original) else None)
        if port:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            try:
                ready, last_error = probe_rom(port, min(4, remaining))
                if ready:
                    return port
            except subprocess.TimeoutExpired:
                last_error = "ROM synchronization timed out on %s" % port
        time.sleep(min(0.25, max(0, deadline - time.monotonic())))
    raise FlashError("ESP32-S3 ROM did not respond. Close serial clients, or enter "
                     "download mode with BOOT/RESET and run make flash-download.\n"
                     + last_error)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--download", "-d", action="store_true",
                      help="board is already in download mode")
    mode.add_argument("--enter-only", action="store_true",
                      help="enter and verify download mode without building/flashing")
    parser.add_argument("port", nargs="?", default=os.environ.get("PORT"))
    args = parser.parse_args(argv)
    try:
        if not args.enter_only:
            result = subprocess.call(["idf.py", "build"])
            if result:
                return result
        port = pick_port(args.port)
        if not args.download:
            print("requesting bootloader on %s" % port, flush=True)
            try:
                send_bootloader(port)
            except (serial.SerialException, OSError, TimeoutError, ValueError) as exc:
                # No correlated CSV response: the board may already be rebooting
                # into the ROM (or already be in it).  Only a successful ROM
                # handshake permits flashing in that case.
                print("command response unavailable (%s); checking ROM" % exc, flush=True)
        port = wait_for_rom(port)
        print("ESP32-S3 ROM confirmed on %s" % port, flush=True)
        if args.enter_only:
            return 0
        result = subprocess.call(["idf.py", "-p", port, "flash"])
        if result == 0:
            print("flash completed", flush=True)
        return result
    except (FlashError, OSError) as exc:
        print("flash: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
