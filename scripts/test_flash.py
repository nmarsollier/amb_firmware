import contextlib
import io
import sys
import time
import unittest
from pathlib import Path
from unittest.mock import patch, Mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import flash


def _byte_reader(data):
    """Return a `connection.read(n)` that yields `data` one byte at a time."""
    it = iter(data)

    def read(n):
        out = b""
        for _ in range(n):
            try:
                out += bytes([next(it)])
            except StopIteration:
                break
        return out

    return read


def _line_iter(lines):
    """Return a `read_csv_line` side effect that yields `lines`, then times out."""
    it = iter(lines)

    def read(connection, deadline):
        try:
            return next(it)
        except StopIteration:
            raise TimeoutError("no complete CSV response")

    return read


class FlashTests(unittest.TestCase):
    def test_ambiguous_or_missing_port_rejected(self):
        for ports in ([], ["a", "b"]):
            with patch.object(flash, "list_ports", return_value=ports):
                with self.assertRaises(flash.FlashError):
                    flash.pick_port()

    def test_explicit_port(self):
        self.assertEqual(flash.pick_port("chosen"), "chosen")

    def test_same_or_changed_port_requires_rom(self):
        for candidate in ("app", "rom"):
            with patch.object(flash, "list_ports", return_value=[candidate]), \
                 patch.object(flash, "probe_rom", return_value=(True, "")) as probe:
                self.assertEqual(flash.wait_for_rom("app"), candidate)
                self.assertEqual(probe.call_args.args[0], candidate)

    def test_multiple_reconnected_ports_rejected(self):
        with patch.object(flash, "list_ports", return_value=["a", "b"]), \
             patch.object(flash, "probe_rom") as probe:
            with self.assertRaises(flash.FlashError):
                flash.wait_for_rom("app")
            probe.assert_not_called()

    def test_existing_port_without_rom_does_not_succeed(self):
        with patch.object(flash, "list_ports", return_value=["app"]), \
             patch.object(flash, "probe_rom", return_value=(False, "not ROM")):
            with self.assertRaisesRegex(flash.FlashError, "ROM did not respond"):
                flash.wait_for_rom("app", timeout=0.01)

    # ── CSV line framing ──────────────────────────────────────────

    def test_read_csv_line_lf(self):
        connection = Mock()
        connection.read.side_effect = _byte_reader(b"0,1,0,2,1,amb,0.1.0,9\n")
        self.assertEqual(flash.read_csv_line(connection, time.monotonic() + 1),
                         "0,1,0,2,1,amb,0.1.0,9")

    def test_read_csv_line_crlf(self):
        connection = Mock()
        connection.read.side_effect = _byte_reader(b"0,1,0,2,1,amb,0.1.0,9\r\n")
        self.assertEqual(flash.read_csv_line(connection, time.monotonic() + 1),
                         "0,1,0,2,1,amb,0.1.0,9")

    def test_read_csv_line_bad_cr(self):
        connection = Mock()
        connection.read.side_effect = _byte_reader(b"0,1\rx\n")
        with self.assertRaises(ValueError):
            flash.read_csv_line(connection, time.monotonic() + 1)

    def test_read_csv_line_embedded_nul(self):
        connection = Mock()
        connection.read.side_effect = _byte_reader(b"0,1\x00\n")
        with self.assertRaises(ValueError):
            flash.read_csv_line(connection, time.monotonic() + 1)

    def test_read_csv_line_timeout(self):
        connection = Mock()
        connection.read.return_value = b""
        with self.assertRaises(TimeoutError):
            flash.read_csv_line(connection, time.monotonic() + 0.01)

    def test_oversized_line_rejected(self):
        connection = Mock()
        connection.read.side_effect = _byte_reader(b"x" * 513)  # no LF, > 512
        with self.assertRaises(ValueError):
            flash.read_csv_line(connection, time.monotonic() + 1)

    # ── handshake / bootloader validation ─────────────────────────

    def test_handshake_accepted(self):
        # Only correlation (cmd/id) and authorization (result) are checked;
        # identity, device-type and firmware fields are deliberately ignored.
        flash.validate_handshake("0,1,0,2,1,amb,0.1.0,9", 1)
        flash.validate_handshake("0,1,0,2,0,mount,9.9.9,9", 1)    # wrong identity/type/version
        flash.validate_handshake("0,1,0,2,1,amb,0.9.0-rc1,9", 1)   # any version
        flash.validate_handshake("0,1,0", 1)                        # minimal 3 fields

    def test_handshake_correlation_or_authorization_aborts(self):
        for bad in (
            "0,2,0,2,1,amb,0.1.0,9",    # wrong id (correlation)
            "1,1,0,2,1,amb,0.1.0,9",    # wrong cmd
            "0,1,1,2,1,amb,0.1.0,9",    # nonzero result (rejection)
            "0,1,3,2,1,amb,0.1.0,9",    # incompatible protocol (result=3)
            "0,1",                      # short arity
            "0,1,abc,2,1,amb,0.1.0,9",  # non-numeric result
            "0,١,0,2,1,amb,0.1.0,1",  # non-ASCII digit id
        ):
            with self.assertRaises(flash.FlashError, msg=bad):
                flash.validate_handshake(bad, 1)

    def test_u32_validator(self):
        # u32: ASCII digits only.
        self.assertEqual(flash._u32("4294967295", "n"), 4294967295)
        for bad in ("", "١", "12a", "4294967296", "1" * 25):
            with self.assertRaises(flash.FlashError, msg=bad):
                flash._u32(bad, "n")

    def test_bootloader_outcomes(self):
        # Valid correlated success: accepted.
        flash.validate_bootloader("24,2,0", 2)
        # Valid correlated nonzero result: explicit rejection → abort.
        with self.assertRaisesRegex(flash.FlashError, "rejected"):
            flash.validate_bootloader("24,2,1", 2)
        # Malformed responses: ambiguous → ValueError (proceed to ROM), not abort.
        for malformed in ("24,2,abc", "24,2,0,0", "24,2", "24,2,99999999999"):
            with self.assertRaises(ValueError, msg=malformed):
                flash.validate_bootloader(malformed, 2)

    # ── send_bootloader flow ──────────────────────────────────────

    def test_send_bootloader_handshake_then_bootloader(self):
        connection = Mock()
        connection.write.side_effect = len
        lines = ["0,1,0,2,1,amb,0.1.0,9", "24,2,0"]
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            flash.send_bootloader("app")
        writes = [c.args[0].decode() for c in connection.write.call_args_list]
        self.assertEqual(writes, ["0,1,2\n", "24,2\n"])

    def test_send_bootloader_ignores_stale(self):
        connection = Mock()
        connection.write.side_effect = len
        # A stale handshake response (wrong id) is ignored; the correlated one
        # is validated; then a stale bootloader response is ignored.
        lines = ["0,9,0,2,1,amb,0.1.0,9", "0,1,0,2,1,amb,0.1.0,9",
                 "24,9,0", "24,2,0"]
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            flash.send_bootloader("app")
        writes = [c.args[0].decode() for c in connection.write.call_args_list]
        self.assertEqual(writes, ["0,1,2\n", "24,2\n"])

    def test_send_bootloader_rejection_aborts(self):
        connection = Mock()
        connection.write.side_effect = len
        lines = ["0,1,0,2,1,amb,0.1.0,9", "24,2,1"]  # result=1 → reject
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            with self.assertRaisesRegex(flash.FlashError, "rejected"):
                flash.send_bootloader("app")

    def test_send_bootloader_ambiguous_timeout(self):
        connection = Mock()
        connection.write.side_effect = len
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=TimeoutError()):
            serial.return_value.__enter__.return_value = connection
            with self.assertRaises(TimeoutError):
                flash.send_bootloader("app")

    def test_post_bootloader_timeout_no_retransmit(self):
        connection = Mock()
        connection.write.side_effect = len
        # HANDSHAKE completes, BOOTLOADER is transmitted, then no response.
        lines = ["0,1,0,2,1,amb,0.1.0,9"]
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            with self.assertRaises(TimeoutError):
                flash.send_bootloader("app")
        writes = [c.args[0].decode() for c in connection.write.call_args_list]
        self.assertEqual(writes, ["0,1,2\n", "24,2\n"])  # no BOOTLOADER retransmit

    def test_malformed_bootloader_is_ambiguous(self):
        connection = Mock()
        connection.write.side_effect = len
        lines = ["0,1,0,2,1,amb,0.1.0,9", "24,2,abc"]  # malformed BOOTLOADER result
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            with self.assertRaises(ValueError):
                flash.send_bootloader("app")
        writes = [c.args[0].decode() for c in connection.write.call_args_list]
        self.assertEqual(writes, ["0,1,2\n", "24,2\n"])  # no BOOTLOADER retransmit

    def test_incomplete_bootloader_write_is_ambiguous(self):
        connection = Mock()

        def write(data):
            # The handshake write completes; the BOOTLOADER write is short.
            return len(data) if data == b"0,1,2\n" else len(data) - 1

        connection.write.side_effect = write
        lines = ["0,1,0,2,1,amb,0.1.0,9"]
        with patch.object(flash.serial, "Serial") as serial, \
             patch.object(flash, "read_csv_line", side_effect=_line_iter(lines)):
            serial.return_value.__enter__.return_value = connection
            with self.assertRaises(TimeoutError):
                flash.send_bootloader("app")
        writes = [c.args[0].decode() for c in connection.write.call_args_list]
        self.assertEqual(writes, ["0,1,2\n", "24,2\n"])  # no BOOTLOADER retransmit

    # ── top-level flow ────────────────────────────────────────────

    def run_flow(self, args, build_result=0, send_error=None, rom_error=None, flash_result=0):
        events = []
        def call(command):
            events.append(command[-1])
            return build_result if command[-1] == "build" else flash_result
        def send(port):
            events.append("send")
            if send_error:
                raise send_error
        def rom(port):
            events.append("rom")
            if rom_error:
                raise rom_error
            return "rom-port"
        with patch.object(flash.subprocess, "call", side_effect=call), \
             patch.object(flash, "pick_port", return_value="app"), \
             patch.object(flash, "send_bootloader", side_effect=send), \
             patch.object(flash, "wait_for_rom", side_effect=rom):
            result = flash.main(args)
        return result, events

    def test_build_failure_never_touches_device(self):
        self.assertEqual(self.run_flow([], build_result=2), (2, ["build"]))

    def test_ambiguous_or_already_rom_can_flash_after_handshake(self):
        self.assertEqual(self.run_flow([], send_error=TimeoutError()),
                         (0, ["build", "send", "rom", "flash"]))

    def test_malformed_bootloader_ambiguous_proceeds_to_rom(self):
        # A malformed BOOTLOADER response is ambiguous, not a rejection: the flow
        # proceeds to ROM verification (which must succeed to flash).
        self.assertEqual(self.run_flow([], send_error=ValueError()),
                         (0, ["build", "send", "rom", "flash"]))

    def test_rejection_never_flashes(self):
        self.assertEqual(self.run_flow([], send_error=flash.FlashError("rejected")),
                         (1, ["build", "send"]))

    def test_rom_failure_never_flashes(self):
        self.assertEqual(self.run_flow([], rom_error=flash.FlashError("no ROM")),
                         (1, ["build", "send", "rom"]))

    def test_download_skips_app_command_and_propagates_flash_failure(self):
        self.assertEqual(self.run_flow(["--download"], flash_result=3),
                         (3, ["build", "rom", "flash"]))

    def test_enter_only_never_builds_or_flashes(self):
        self.assertEqual(self.run_flow(["--enter-only"]), (0, ["send", "rom"]))


if __name__ == "__main__":
    with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        result = unittest.main(exit=False)
    print("%d tests; failures=%d errors=%d" %
          (result.result.testsRun, len(result.result.failures), len(result.result.errors)))
    for test, detail in result.result.failures + result.result.errors:
        print(test, detail)
    sys.exit(not result.result.wasSuccessful())
