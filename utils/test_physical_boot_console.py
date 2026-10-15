# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise boot-phase fatal detection through a local PTY transport."""

from contextlib import redirect_stderr, redirect_stdout
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location(
    "physical_boot_console", Path(__file__).with_name("physical-boot-console.py"))
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)

TRANSPORT = r"""
import json
import os
import sys
import time

config = json.loads(sys.argv[1])

def emit(text):
    os.write(1, text.encode())

def command(expected, early=""):
    received = os.read(0, 1)
    if early:
        emit(early)
    while not received.endswith(b"\r"):
        if config["read_delay"]:
            time.sleep(config["read_delay"])
        data = os.read(0, 1)
        if not data:
            sys.exit(2)
        received += data
    if received != expected.encode() + b"\r":
        emit("PANIC: unexpected command\n")
        sys.exit(3)

emit(config["initial"])
for expected, response in config["preparation"]:
    command(expected)
    emit(response)
command(config["boot_command"], config["early_boot"])
emit(config["boot_output"])
while os.read(0, 1):
    pass
"""


class PhysicalBootConsoleTest(unittest.TestCase):
    def arguments(self, directory, commands=(), boot_fatal=()):
        arguments = [
            "physical-boot-console.py", "--host", "fixture.invalid", "--port", "1234",
            "--log-dir", str(directory), "--boot-command", "boot kernel.efi",
            "--prompt", r"Shell> $", "--require", r"^SELFTEST PASS$",
            "--require", r"^login: $", "--fatal", r"PANIC:",
            "--timeout", "3", "--settle-seconds", "0.2",
        ]
        for command in commands:
            arguments += ["--command", command]
        for expression in boot_fatal:
            arguments += ["--boot-fatal", expression]
        return arguments

    def observe(self, *, initial="Shell> ", preparation=(),
                boot_output="SELFTEST PASS\nlogin: \n", early_boot="",
                boot_fatal=(r"PBL, Start", r"RESET detected"), read_size=65536,
                boot_command="boot kernel.efi", send_chunk_bytes=0, send_interval=0.02,
                max_write=1, read_delay=0, writes=None, block_cr=False,
                cr_blocks=0, timeout=3, settle_seconds=0.2):
        real_popen = subprocess.Popen
        real_read, real_write = os.read, os.write
        pending_early = bytearray()
        boot_writes = []
        submitted = 0
        preparation_bytes = sum(len(command.encode()) + 1 for command, _ in preparation)
        wait_for_early = False
        if writes is None:
            writes = []
        config = {
            "initial": initial, "preparation": preparation,
            "boot_command": boot_command, "early_boot": early_boot,
            "boot_output": boot_output, "read_delay": read_delay,
        }

        def transport(_command, **kwargs):
            return real_popen([sys.executable, "-u", "-c", TRANSPORT,
                               json.dumps(config)], **kwargs)

        def read(descriptor, size):
            nonlocal wait_for_early
            data = real_read(descriptor, min(size, read_size))
            if wait_for_early:
                pending_early.extend(data)
                if pending_early.endswith(early_boot.encode()):
                    wait_for_early = False
            return data

        def write(descriptor, data):
            nonlocal submitted, wait_for_early, cr_blocks
            if wait_for_early:
                raise BlockingIOError()
            boot = submitted >= preparation_bytes
            if boot and submitted == preparation_bytes:
                wait_for_early = bool(early_boot)
            if block_cr and data == b"\r":
                raise BlockingIOError()
            if data == b"\r" and cr_blocks:
                cr_blocks -= 1
                raise BlockingIOError()
            count = real_write(descriptor, data[:max_write])
            writes.append((time.monotonic(), data, data[:count]))
            if boot:
                boot_writes.append(data[:count])
            submitted += count
            return count

        with tempfile.TemporaryDirectory(prefix="physical-boot-test-") as temporary:
            directory = Path(temporary)
            arguments = self.arguments(directory, (item[0] for item in preparation), boot_fatal)
            arguments += ["--boot-command", boot_command,
                          "--send-chunk-bytes", str(send_chunk_bytes),
                          "--send-interval", str(send_interval),
                          "--timeout", str(timeout), "--settle-seconds", str(settle_seconds)]
            with patch.object(sys, "argv", arguments):
                args = console.parse_args()
            with patch.object(console.subprocess, "Popen", side_effect=transport), \
                    patch.object(console.os, "read", side_effect=read), \
                    patch.object(console.os, "write", side_effect=write), \
                    redirect_stdout(io.StringIO()):
                result = console.run(args)
            outcome = json.loads((directory / "outcome.json").read_text())
            clean = (directory / "console.log").read_text()
            raw = (directory / "console.raw").read_bytes()
        return result, outcome, clean, raw, boot_writes

    def test_preparation_reset_banners_do_not_fail_the_boot(self):
        result, outcome, clean, _, _ = self.observe(
            initial="PBL, Start\nShell> ",
            preparation=[("reset", "RESET detected\nPBL, Start\nShell> ")])
        self.assertEqual(result, 0, outcome)
        self.assertEqual(outcome["commands_sent"], ["reset", "boot kernel.efi"])
        self.assertEqual(outcome["boot_fatal_patterns"], [r"PBL, Start", r"RESET detected"])
        self.assertIn("RESET detected", clean)
        self.assertIsNone(outcome["fatal_match"])

    def test_native_reset_fails_before_any_required_marker(self):
        result, outcome, _, _, _ = self.observe(boot_output="RESET detected\n")
        self.assertEqual(result, 1)
        self.assertEqual(outcome["phase"], "boot markers")
        self.assertEqual(outcome["fatal_match"], {
            "pattern": "RESET detected", "text": "RESET detected"})
        self.assertIn("fatal boot output", outcome["reason"])

    def test_existing_fatal_still_applies_during_preparation(self):
        result, outcome, _, _, _ = self.observe(initial="PANIC: preparation\nShell> ")
        self.assertEqual(result, 1)
        self.assertEqual(outcome["commands_sent"], [])
        self.assertEqual(outcome["fatal_match"]["pattern"], "PANIC:")
        self.assertIn("initial prompt", outcome["reason"])

    def test_boot_fatal_is_optional(self):
        result, outcome, _, _, _ = self.observe(
            boot_output="PBL, Start\nSELFTEST PASS\nlogin: \n", boot_fatal=())
        self.assertEqual(result, 0, outcome)
        self.assertEqual(outcome["boot_fatal_patterns"], [])

    def test_short_boot_writes_keep_early_reset_output_out_of_boot_text(self):
        result, outcome, clean, _, writes = self.observe(
            early_boot="PBL, Start\nRESET detected\n", read_size=1)
        self.assertEqual(result, 0, outcome)
        self.assertEqual(b"".join(writes), b"boot kernel.efi\r")
        self.assertEqual(len(writes), len(b"boot kernel.efi\r"))
        self.assertIn("PBL, Start", clean)
        self.assertEqual(outcome["matched_requirements"], [r"^SELFTEST PASS$", r"^login: $"])

    def test_split_reset_and_escape_sequences_fail_after_required_markers(self):
        result, outcome, clean, raw, _ = self.observe(
            boot_output="SELFTEST PASS\nlogin: \n\x1b[31mPBL, Start\x1b[0m\n",
            read_size=1)
        self.assertEqual(result, 1)
        self.assertEqual(outcome["missing_requirements"], [])
        self.assertEqual(outcome["fatal_match"]["text"], "PBL, Start")
        self.assertIn(b"\x1b[31m", raw)
        self.assertNotIn("\x1b", clean)

    def test_boot_command_echo_does_not_trigger_boot_fatal(self):
        result, outcome, _, _, _ = self.observe(
            boot_output="Shell> boot kernel.efi\nSELFTEST PASS\nlogin: \n",
            boot_fatal=(r"boot kernel\.efi",), read_size=1)
        self.assertEqual(result, 0, outcome)
        self.assertIsNone(outcome["fatal_match"])

    def test_boot_fatal_rejects_invalid_or_empty_regexes(self):
        for expression in ("[", "a*"):
            with self.subTest(expression=expression), \
                    patch.object(sys, "argv", self.arguments(Path("unused"), boot_fatal=[expression])), \
                    redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as raised:
                console.parse_args()
            self.assertEqual(raised.exception.code, 2)

    def test_paced_long_commands_reach_a_slow_reader_once_despite_short_writes(self):
        prefix = "boot kernel.efi "
        command = prefix + "x" * (271 - len(prefix))
        writes = []
        interval = 0.003
        result, outcome, _, _, boot_writes = self.observe(
            preparation=[("map -r", "Shell> ")], boot_command=command,
            send_chunk_bytes=16, send_interval=interval, max_write=7,
            read_delay=0.0005, writes=writes)
        self.assertEqual(result, 0, outcome)
        self.assertEqual(outcome["commands_sent"], ["map -r", command])
        self.assertEqual(outcome["send_chunk_bytes"], 16)
        self.assertEqual(outcome["send_interval"], interval)
        self.assertEqual(b"".join(item[2] for item in writes),
                         b"map -r\r" + command.encode() + b"\r")
        self.assertEqual(b"".join(boot_writes), command.encode() + b"\r")
        for _, offered, _ in writes:
            self.assertLessEqual(len(offered), 16)
            if b"\r" in offered:
                self.assertEqual(offered, b"\r")
        for previous, current in zip(writes, writes[1:]):
            self.assertGreaterEqual(current[0] - previous[0], interval * 0.9)

    def test_unqueued_final_cr_keeps_boot_gates_closed_until_timeout(self):
        result, outcome, clean, _, writes = self.observe(
            early_boot="SELFTEST PASS\nlogin: \n", send_chunk_bytes=32,
            send_interval=0.001, max_write=4096, block_cr=True,
            timeout=0.2, settle_seconds=0.01)
        self.assertEqual(result, 1)
        self.assertEqual(outcome["phase"], "sending boot command")
        self.assertIn("timeout", outcome["reason"])
        self.assertEqual(outcome["commands_sent"], [])
        self.assertEqual(outcome["matched_requirements"], [])
        self.assertIn("SELFTEST PASS", clean)
        self.assertEqual(b"".join(writes), b"boot kernel.efi")

    def test_all_phase_fatal_is_read_during_the_pacing_interval(self):
        result, outcome, _, _, writes = self.observe(
            early_boot="PANIC: paced input\n", send_chunk_bytes=4,
            send_interval=0.5, max_write=4096, timeout=1, settle_seconds=0.01)
        self.assertEqual(result, 1)
        self.assertIn("fatal output during sending boot command", outcome["reason"])
        self.assertEqual(outcome["commands_sent"], [])
        self.assertEqual(b"".join(writes), b"boot")

    def test_paced_cr_completion_opens_boot_fatal_detection(self):
        result, outcome, _, _, writes = self.observe(
            boot_output="PBL, Start\n", send_chunk_bytes=3,
            send_interval=0.001, max_write=2, cr_blocks=2)
        self.assertEqual(result, 1)
        self.assertEqual(outcome["commands_sent"], ["boot kernel.efi"])
        self.assertEqual(outcome["fatal_match"]["text"], "PBL, Start")
        self.assertEqual(b"".join(writes), b"boot kernel.efi\r")

    def test_default_unpaced_mode_preserves_the_combined_command_write(self):
        with patch.object(sys, "argv", self.arguments(Path("unused"))):
            self.assertEqual(console.parse_args().send_chunk_bytes, 0)
        writes = []
        result, outcome, _, _, _ = self.observe(max_write=4096, writes=writes)
        self.assertEqual(result, 0, outcome)
        self.assertEqual(len(writes), 1)
        self.assertEqual(writes[0][1:], (b"boot kernel.efi\r", b"boot kernel.efi\r"))

    def test_pacing_rejects_invalid_sizes_and_intervals(self):
        for option, value in (("--send-chunk-bytes", "-1"),
                              ("--send-chunk-bytes", "1.5"),
                              ("--send-interval", "-0.01"),
                              ("--send-interval", "nan"),
                              ("--send-interval", "inf")):
            arguments = self.arguments(Path("unused")) + [option, value]
            with self.subTest(option=option, value=value), \
                    patch.object(sys, "argv", arguments), redirect_stderr(io.StringIO()), \
                    self.assertRaises(SystemExit) as raised:
                console.parse_args()
            self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
