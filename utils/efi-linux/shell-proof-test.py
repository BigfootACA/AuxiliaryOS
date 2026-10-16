#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that Linux handoff proofs require real, current shell execution."""

import subprocess
import unittest
from shell_proof import ShellProof


class ShellProofTest(unittest.TestCase):
    def setUp(self):
        self.proof = ShellProof()
        self.marker = "EFI-HANDOFF-PROC-PASS"
        self.command = self.proof.command(self.marker)
        self.output = subprocess.check_output(["/bin/sh", "-c", self.command])

    def test_executed_shell_output(self):
        self.assertTrue(self.proof.contains(self.output, self.marker))

    def test_kernel_log_before_newline(self):
        joined = self.output.rstrip(b"\n") + b"usb 1-4: new full-speed USB device\r\n\r\n"
        self.assertTrue(self.proof.contains(joined, self.marker))

    def test_command_echo_is_not_execution(self):
        self.assertFalse(self.proof.contains(self.command.encode() + b"\r\n", self.marker))

    def test_wrapped_command_echo_is_not_execution(self):
        command = self.command.encode()
        wrapped = b"\r\n".join(command[offset:offset + 72] for offset in range(0, len(command), 72))
        self.assertFalse(self.proof.contains(wrapped, self.marker))

    def test_prior_invocation_is_not_current_execution(self):
        self.assertFalse(ShellProof().contains(self.output, self.marker))

    def test_incomplete_frame_is_rejected(self):
        self.assertFalse(self.proof.contains(self.output.rstrip(b"\n")[:-1], self.marker))

    def test_corrupt_frame_is_rejected(self):
        corrupt = self.output.replace(self.marker.encode(), b"EFI-HANDOFF-PROC-FAIL")
        self.assertFalse(self.proof.contains(corrupt, self.marker))

    def test_failed_shell_condition_emits_no_proof(self):
        result = subprocess.run(["/bin/sh", "-c", self.proof.check(self.marker, "false")], capture_output=True, check=True)
        self.assertFalse(self.proof.contains(result.stdout, self.marker))
        self.assertTrue(self.proof.contains(result.stdout, self.marker + "-FAIL"))

    def test_successful_condition_emits_only_success(self):
        output = subprocess.check_output(["/bin/sh", "-c", self.proof.check(self.marker, "true")])
        self.assertTrue(self.proof.contains(output, self.marker))
        self.assertFalse(self.proof.contains(output, self.marker + "-FAIL"))

    def test_checked_command_echo_emits_neither_result(self):
        echoed = self.proof.check(self.marker, "true").encode()
        self.assertFalse(self.proof.contains(echoed, self.marker))
        self.assertFalse(self.proof.contains(echoed, self.marker + "-FAIL"))

    def test_unbounded_and_multiline_commands_are_rejected(self):
        for condition in ("true " * 1024, "true\nfalse", "true\rfalse"):
            with self.subTest(condition=condition), self.assertRaises(ValueError):
                self.proof.check(self.marker, condition)

    def test_invalid_marker_is_rejected(self):
        for marker in ("", "bad:frame", "bad\nframe", "$(uname)", "not ascii\u00e9"):
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                self.proof.command(marker)


if __name__ == "__main__":
    unittest.main()
