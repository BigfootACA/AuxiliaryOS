#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check serial parsing when kernel output interrupts a JSON reply."""

import importlib.util
import json
from pathlib import Path
import threading
import unittest


path = Path(__file__).with_name("test-confd-desktop.py")
spec = importlib.util.spec_from_file_location("confd_desktop", path)
desktop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(desktop)


class SerialReply(unittest.TestCase):
    def test_kernel_log_inside_json_reply_is_removed(self):
        serial = (
            '{"status":0,"value":'
            '[    6.616463] ERROR: app-registry: permission denied\r\n'
            '{"generation":1}}\r\n'
        )
        reply = desktop.Desktop.COMMAND_FILTER.sub("", serial)
        self.assertEqual(json.loads(reply)["value"], {"generation": 1})


class ShellCrash(unittest.TestCase):
    def close(self, serial):
        guest = desktop.Desktop.__new__(desktop.Desktop)
        guest.process = guest.reader = guest.serial = guest.qmp = guest.transcript = guest.sockets = None
        guest.stopping = threading.Event()
        guest.history = serial
        guest.close()

    def test_a_crashed_shell_fails_the_test(self):
        with self.assertRaisesRegex(AssertionError, "desktop shell crashed"):
            self.close("linux / # e[   16.0] ERROR: task 9 (desktop-shell) faulted at 0x41464 accessing 0x9b\r\n")

    def test_another_program_crashing_does_not(self):
        self.close("[   16.0] ERROR: task 9 (calculator) faulted at 0x41464 accessing 0x9b\r\n")


if __name__ == "__main__":
    unittest.main()
