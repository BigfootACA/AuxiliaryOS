#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check serial parsing when kernel output interrupts a JSON reply."""

import importlib.util
import json
from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
