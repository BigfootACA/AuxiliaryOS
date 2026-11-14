#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import importlib.util
from io import BytesIO
from pathlib import Path
import unittest


RUNNER = Path(__file__).with_name("run-efi-grub-compat.py")
SPEC = importlib.util.spec_from_file_location("grub_compat", RUNNER)
GRUB_COMPAT = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GRUB_COMPAT)


class ExitedProcess:
    def __init__(self):
        self.stdout = BytesIO()

    def poll(self):
        return 0


class GrubConsole(unittest.TestCase):
    def test_command_omits_complete_markers(self):
        command = GRUB_COMPAT.LINUX_INITRD_COMMAND
        self.assertNotIn(GRUB_COMPAT.LINUX_INITRD_MARKER, command)
        self.assertNotIn(GRUB_COMPAT.LINUX_INITRD_STATUS, command)

    def console(self, data):
        console = GRUB_COMPAT.Console(ExitedProcess(), BytesIO())
        console.full.extend(data)
        console.pending.extend(data)
        return console

    def test_echo_only_does_not_report_guest_execution(self):
        before_command = (
            b"GRUB_LINUX_INITRD_BOOTED\r\n"
            b"GRUB_LINUX_INITRD_EXIT=0\r\n"
            b"EFI Linux shell ready\r\n")
        output_offset = len(before_command)
        command_echo = GRUB_COMPAT.LINUX_INITRD_COMMAND.encode() + b"\r\n"
        console = self.console(before_command + command_echo)

        with self.assertRaises(GRUB_COMPAT.Failure):
            console.receive_line(GRUB_COMPAT.LINUX_INITRD_MARKER, timeout=1,
                                 after=output_offset)
        with self.assertRaises(GRUB_COMPAT.Failure):
            console.receive_line(GRUB_COMPAT.LINUX_INITRD_STATUS, timeout=1,
                                 after=output_offset)

    def test_guest_output_and_zero_status_after_send_pass(self):
        before_command = b"EFI Linux shell ready\r\n"
        output_offset = len(before_command)
        command_echo = GRUB_COMPAT.LINUX_INITRD_COMMAND.encode() + b"\r\n"
        guest_output = (
            GRUB_COMPAT.LINUX_INITRD_MARKER.encode() + b"\r\n" +
            GRUB_COMPAT.LINUX_INITRD_STATUS.encode() + b"\r\n")
        console = self.console(before_command + command_echo + guest_output)

        console.receive_line(GRUB_COMPAT.LINUX_INITRD_MARKER, after=output_offset)
        console.receive_line(GRUB_COMPAT.LINUX_INITRD_STATUS, after=output_offset)


if __name__ == "__main__":
    unittest.main()
