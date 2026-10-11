#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Verify an upstream EFI Linux baseline by sending real serial shell commands."""

import argparse
import os
import selectors
import subprocess
import sys
import time


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--mode", choices=("dt", "acpi"), required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("missing QEMU command")
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = bytearray()
    sent = False
    deadline = time.monotonic() + 120
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    try:
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(timeout=0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if b"Kernel panic" in output or b"Internal error:" in output:
                    raise RuntimeError("Linux reported a fatal boot error")
                if not sent and b"EFI Linux shell ready" in output:
                    checks = (
                        "echo EFI-LINUX-COMMAND-BEGIN; uname -m; "
                        "test -d /sys/firmware/efi && echo EFI-LINUX-EFI-PASS; "
                        "grep -q '^processor' /proc/cpuinfo && echo EFI-LINUX-PROC-PASS; "
                        "test \"$(grep -c '^processor' /proc/cpuinfo)\" -eq 4 && echo EFI-LINUX-SMP-PASS; "
                    )
                    if args.mode == "acpi":
                        checks += "test -s /sys/firmware/acpi/tables/FACP && echo EFI-LINUX-ACPI-PASS; "
                    else:
                        checks += "test -d /sys/firmware/devicetree/base && echo EFI-LINUX-DT-PASS; "
                    checks += "echo EFI-LINUX-COMMAND-END; poweroff -f\n"
                    process.stdin.write(checks.encode())
                    process.stdin.flush()
                    sent = True
                if process.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError("Linux baseline exceeded its boot and console deadline")
        required = [
            b"EFI Linux shell ready", b"EFI-LINUX-COMMAND-BEGIN", b"aarch64",
            b"EFI-LINUX-EFI-PASS", b"EFI-LINUX-PROC-PASS", b"EFI-LINUX-SMP-PASS", b"EFI-LINUX-COMMAND-END",
            b"EFI-LINUX-ACPI-PASS" if args.mode == "acpi" else b"EFI-LINUX-DT-PASS",
        ]
        # The shell echoes command text; require each success marker as its own output line.
        lines = output.replace(b"\r", b"").splitlines()
        for marker in required:
            if marker not in lines:
                raise RuntimeError(f"missing actual guest output: {marker.decode()}")
        if process.returncode != 0:
            raise RuntimeError(f"QEMU returned {process.returncode}")
        print(f"PASS: upstream EFI Linux {args.mode} baseline entered and exercised its shell")
        return 0
    finally:
        selector.close()
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        process.stdin.close()
        process.stdout.close()


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
