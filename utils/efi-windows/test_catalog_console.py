#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise retained optical boot control through real mock UART/QMP sockets."""

import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time
import unittest


class CatalogConsoleTest(unittest.TestCase):
    def dialogue(self, resume, status, valid, launch_failure=False, preserve_log=False, execution="el0", reported=None):
        output = Path(os.environ.get("O", "build-agent2"))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="catalog-", dir=output) as temporary:
            directory = Path(temporary)
            uart = socket.socket(socket.AF_UNIX)
            uart.bind(str(directory / "uart.sock"))
            uart.listen()
            monitor = socket.socket(socket.AF_UNIX)
            monitor.bind(str(directory / "qmp.sock"))
            monitor.listen()
            monitor.settimeout(0.1)
            done = threading.Event()
            state = {"commands": [], "launch": None, "key": None, "connection": None, "statuses": []}
            errors = []

            def serial():
                try:
                    connection, _ = uart.accept()
                    state["connection"] = connection
                    with connection, connection.makefile("rb") as stream:
                        if not resume:
                            connection.sendall(b"efi-test login: ")
                        for line in stream:
                            command = line.decode().strip().lstrip("\x15")
                            state["commands"].append(command)
                            if not command or command == "root" or command.startswith("killall -STOP"):
                                connection.sendall(b"\r\n# ")
                            elif command.startswith("efi create"):
                                connection.sendall(b"$ " + line + b"$ ")
                                time.sleep(0.05)
                                mode = reported or execution
                                connection.sendall(
                                    f"\r\n9 generation=1 execution={mode} state=live pages=4096 free=4096 physical=0x46000000\r\n$ ".encode()
                                )
                            elif command.startswith("efi run"):
                                state["launch"] = time.monotonic()
                                if launch_failure:
                                    connection.sendall(b"efi: run: No such file or directory\r\n$ ")
                            elif command != "killall -CONT desktop-session":
                                errors.append("unexpected command: " + command)
                except Exception as error:
                    errors.append(str(error))

            def qmp():
                try:
                    while not done.is_set():
                        try:
                            connection, _ = monitor.accept()
                        except socket.timeout:
                            continue
                        with connection, connection.makefile("rb") as stream:
                            connection.sendall(b'{"QMP":{}}\n')
                            for line in stream:
                                command = json.loads(line)["execute"]
                                result = {}
                                if command == "query-status":
                                    running = state["launch"] is not None and time.monotonic() - state["launch"] > 0.3
                                    state["statuses"].append(running)
                                    result = {"running": running, "status": "running" if running else "debug"}
                                elif command == "send-key":
                                    state["key"] = time.monotonic()
                                elif command != "qmp_capabilities":
                                    errors.append("unexpected QMP command: " + command)
                                connection.sendall(json.dumps({"return": result}).encode() + b"\n")
                                if command == "send-key":
                                    state["connection"].sendall(b"Runtime 9 generation 1: EFI_STATUS=0x")
                                    time.sleep(0.05)
                                    state["connection"].sendall(f"{status:016x} valid={valid} exit=0".encode())
                                    time.sleep(0.05)
                                    state["connection"].sendall(b"\r\n$ ")
                except Exception as error:
                    errors.append(str(error))

            threads = [threading.Thread(target=operation, daemon=True) for operation in (serial, qmp)]
            for thread in threads:
                thread.start()
            arguments = [
                "python3", str(Path(__file__).with_name("catalog-console.py")), str(directory),
                "--observe-seconds", "4", "--boot-key-delay", "0.12", "--stop-desktop",
                "--execution", execution,
            ]
            if resume:
                arguments += ["--resume-shell", "--runtime", "7"]
            old_log = directory / "catalog-console.log"
            old_contents = b"preserved previous EFI boot attempt\n"
            if preserve_log:
                old_log.write_bytes(old_contents)
                arguments += ["--log", str(directory / "retry.log")]
            try:
                result = subprocess.run(arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=7)
            finally:
                done.set()
                for thread in threads:
                    thread.join(1)
                uart.close()
                monitor.close()
            self.assertNotIn("Traceback", result.stdout)
            if reported is not None and reported != execution:
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("requested EFI execution mode was not created", result.stdout)
                self.assertIsNone(state["launch"])
                self.assertIsNone(state["key"])
            elif launch_failure:
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn("EFI launch failed: No such file or directory", result.stdout)
                self.assertNotIn("RETURNED:", result.stdout)
                self.assertIsNone(state["key"])
            else:
                self.assertEqual(result.returncode, 0 if valid and status == 0 else 1, result.stdout)
                self.assertIn("RETURNED:", result.stdout)
                self.assertIn(False, state["statuses"])
                self.assertIn(True, state["statuses"])
                self.assertGreaterEqual(state["key"] - state["launch"], 0.42)
            self.assertEqual(any(command.startswith("efi create") for command in state["commands"]), not resume)
            if not resume:
                self.assertIn(f"efi create --pages 4096 --execution {execution}", state["commands"])
            self.assertIn("killall -CONT desktop-session", state["commands"])
            self.assertFalse(errors, errors)
            if preserve_log:
                self.assertEqual(old_log.read_bytes(), old_contents)
                self.assertTrue((directory / "retry.log").stat().st_size)

    def test_login_with_stale_prompt_and_fragmented_error(self):
        self.dialogue(False, 0x8000000000000011, 1)

    def test_reused_runtime_success_survives_desktop_restoration(self):
        self.dialogue(True, 0, 1)

    def test_reset_without_valid_image_status_is_not_success(self):
        self.dialogue(True, 0, 0)

    def test_launch_rejection_preserves_the_existing_shell(self):
        self.dialogue(True, 0, 0, launch_failure=True)

    def test_new_log_preserves_prior_attempt_on_same_vm(self):
        self.dialogue(True, 0, 1, preserve_log=True)

    def test_native_el1_runtime_is_requested_and_observed(self):
        self.dialogue(False, 0, 1, execution="el1")

    def test_el0_runtime_cannot_satisfy_requested_el1(self):
        self.dialogue(False, 0, 1, execution="el1", reported="el0")


if __name__ == "__main__":
    unittest.main()
