#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch


class ConsoleTests(unittest.TestCase):
    def dialogue(self, final, successful):
        root = Path(os.environ.get("O", Path(__file__).resolve().parents[2] / "build-agent2"))
        root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="xhci.", dir=root) as name:
            directory = Path(name)
            log = directory / "uart.log"
            log.touch()
            endpoint = directory / "uart.sock"
            finished = threading.Event()
            errors = []
            spec = importlib.util.spec_from_file_location("xhci_console", Path(__file__).with_name("xhci-console.py"))
            helper = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(helper)
            with socket.socket(socket.AF_UNIX) as listener:
                listener.bind(str(endpoint))
                listener.listen(1)
                listener.settimeout(5)

                def serial():
                    try:
                        with listener.accept()[0] as connection, log.open("wb", buffering=0) as stream:
                            connection.settimeout(5)

                            def emit(data):
                                stream.write(data)
                                connection.sendall(data)

                            def receive():
                                command = bytearray()
                                while not command.endswith(b"\n"):
                                    data = connection.recv(4096)
                                    if not data:
                                        raise RuntimeError("controller closed before sending its command")
                                    command.extend(data)
                                return bytes(command)

                            emit(b"USB HID boot keyboard ready\nQEMU USB tablet ready\nefi-test login:")
                            if receive() != b"root\n":
                                raise RuntimeError("missing real login")
                            emit(b"\nWelcome\n# ")
                            command = receive()
                            if command != b"efi_xhci_suffix=PASS; echo EFI-XHCI-INIT-$efi_xhci_suffix; poweroff -f\n":
                                raise RuntimeError("missing real shell acceptance command")
                            stream.write(command + final)
                            finished.set()
                    except Exception as error:
                        errors.append(error)
                        finished.set()

                worker = threading.Thread(target=serial, daemon=True)
                worker.start()

                def probe(pid, signal):
                    self.assertEqual(signal, 0)
                    if finished.is_set():
                        raise ProcessLookupError()

                arguments = ["xhci-console", "--socket", str(endpoint), "--log", str(log), "--pid", "12345"]
                with (
                    patch.object(sys, "argv", arguments),
                    patch.object(helper.os, "kill", probe),
                    contextlib.redirect_stdout(io.StringIO()),
                ):
                    if successful:
                        helper.run()
                    else:
                        with self.assertRaisesRegex(RuntimeError, "VM exited before"):
                            helper.run()
                worker.join(5)
                self.assertFalse(worker.is_alive())
                self.assertFalse(errors, errors)

    def test_final_uart_line_after_process_exit(self):
        self.dialogue(b"EFI-XHCI-INIT-PASS\r\nPowering off\r\n", True)

    def test_kernel_log_between_marker_and_newline(self):
        self.dialogue(b"EFI-XHCI-INIT-PASS[    0.732790] INFO: window-present\r\n\r\nPowering off\r\n", True)

    def test_userspace_log_between_marker_and_newline(self):
        self.dialogue(b"EFI-XHCI-INIT-PASSwindow-manager: ready on output 0\r\n\r\nPowering off\r\n", True)

    def test_split_marker_is_not_acceptance(self):
        self.dialogue(b"EFI-XHCI-INIT-window-manager: ready on output 0\r\nPASS\r\nPowering off\r\n", False)

    def test_echoed_command_is_not_acceptance(self):
        self.dialogue(b"Powering off\r\n", False)


if __name__ == "__main__":
    unittest.main()
