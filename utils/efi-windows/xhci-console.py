#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require actual xHCI enumeration and native init/shell execution before shutdown."""

import argparse
import os
import re
import socket
import time


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--pid", required=True, type=int)
    args = parser.parse_args()
    connection = None
    log = None
    phase = "login"
    accumulated = bytearray()
    deadline = time.monotonic() + 150
    try:
        while time.monotonic() < deadline:
            os.kill(args.pid, 0)
            if log is None:
                try:
                    log = open(args.log, "rb", buffering=0)
                except FileNotFoundError:
                    time.sleep(0.02)
                    continue
            if connection is None:
                candidate = socket.socket(socket.AF_UNIX)
                candidate.settimeout(0.01)
                try:
                    candidate.connect(args.socket)
                except (FileNotFoundError, ConnectionRefusedError):
                    candidate.close()
                else:
                    connection = candidate
            if connection is not None:
                try:
                    connection.recv(65536)
                except socket.timeout:
                    pass
            accumulated.extend(log.read(65536))
            if b"PANIC:" in accumulated or b"FAIL:" in accumulated:
                raise RuntimeError("actual xHCI/init regression failed")
            if connection is not None and phase == "login" and b"kernel login:" in accumulated:
                connection.sendall(b"root\n")
                phase = "shell"
            ready = b"USB HID boot keyboard ready" in accumulated and b"QEMU USB tablet ready" in accumulated
            if phase == "shell" and ready and re.search(rb"(?:^|\n)[^\r\n]*\$ ", accumulated):
                connection.sendall(b"echo EFI-XHCI-INIT-PASS; poweroff -f\n")
                phase = "shutdown"
            if phase == "shutdown" and re.search(rb"(?:^|\n)EFI-XHCI-INIT-PASS\r?\n", accumulated):
                print("PASS: actual xHCI keyboard/tablet and native init/shell in4GiB")
                return
            time.sleep(0.02)
        raise RuntimeError("actual xHCI/init deadline expired during " + phase)
    finally:
        if log is not None:
            log.close()
        if connection is not None:
            connection.close()


if __name__ == "__main__":
    run()
