#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check VM boot media isolation from real firmware and the host shell."""

import os
import re
import selectors
import subprocess
import sys
import time


def run(log_path, mode, command):
    steps = [
        (b"ls -l /dev/vda /dev/vda1 /dev/vdb && echo MEDIA-HOST-DISKS-PRESENT",
         rb"^MEDIA-HOST-DISKS-PRESENT\r*$"),
    ]
    create = b"efi create --handoff vm --execution el1"
    if mode != "red":
        steps.extend([
            (create + b" --boot-disk vdb", rb"^efi: create: Read-only file system\r*$"),
            (create + b" --boot-disk vda1", rb"^efi: create: Invalid argument\r*$"),
        ])
        create += b" --boot-disk vda"
    steps.append((create, rb"^(\d+) generation=\d+ execution=el1 state=live [^\r\n]+ handoff=vm\r*$"))
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = bytearray()
    deadline = time.monotonic() + 180
    logged_in = False
    step = -1
    expected = None

    def send(line):
        process.stdin.write(line + b"\n")
        process.stdin.flush()
        output.clear()

    try:
        with selectors.DefaultSelector() as poll, open(log_path, "xb", buffering=0) as log:
            poll.register(process.stdout, selectors.EVENT_READ)
            while time.monotonic() < deadline:
                if not poll.select(0.25):
                    continue
                data = os.read(process.stdout.fileno(), 65536)
                if not data:
                    raise RuntimeError("outer QEMU exited before the media result")
                output.extend(data)
                log.write(data)
                if not logged_in and b" login:" in output:
                    send(b"root")
                    logged_in = True
                    continue
                if not logged_in or not re.search(rb"(?:^|\n)[^\r\n]*# $", output):
                    continue
                result = re.search(expected, output, re.MULTILINE) if expected else None
                if expected and not result:
                    raise RuntimeError(f"missing result for boot media step {step}")
                if step == len(steps):
                    verified = (rb"^EFI VM media boot-service checks passed\r*$" if mode != "red" else
                                rb"^FAIL EFI VM media: selected disk Block I/O is absent\r*$")
                    if not re.search(verified, output, re.MULTILINE):
                        raise RuntimeError("missing firmware media assertion")
                    if mode == "green" and not re.search(rb"EFI VM Runtime " + runtime + rb" guest shutdown\r*\n", output):
                        raise RuntimeError("EFI did not prove shutdown after boot media revocation")
                    if mode in ("revocation-red", "debug-red") and not re.search(
                            rb"EFI VM Runtime " + runtime + rb" reclaimed:", output):
                        raise RuntimeError("EFI did not report the guest reset")
                    if mode == "pmu-red":
                        trap = re.search(rb"ARM64 guest exit 4 PC 0x[0-9a-f]+ ESR (0x[0-9a-f]+)[^\r\n]*: 95", output)
                        if not trap or int(trap[1], 16) & ~0x3e0 != 0x6230e41b:
                            raise RuntimeError("EFI did not trap on the post-handoff PMCCNTR_EL0 read")
                    if mode == "breakpoint-red" and not re.search(rb"ARM64 guest exit 9 [^\r\n]+ESR 0xf2001234", output):
                        raise RuntimeError("EFI did not intercept the guest breakpoint before the fix")
                    print({"green": "PASS: EFI VM boot media", "red": "RED: selected disk Block I/O is absent",
                           "revocation-red": "RED: boot media remained available after EBS",
                           "pmu-red": "RED: guest PMCCNTR_EL0 trapped after EBS",
                           "breakpoint-red": "RED: guest breakpoint was not delivered to its vector",
                           "debug-red": "RED: guest debug bank is missing or unusable"}[mode])
                    return
                if step == len(steps) - 1:
                    runtime = result[1]
                    path = b"/efi/vm-media.efi" if mode == "red" else b"'fat://[block:kernel:vda1]/vm-media.efi'"
                    status = {"green": b"0x0000000000000000 valid=1 exit=0", "red": b"0x8000000000000021 valid=1 exit=1",
                              "revocation-red": b"0x8000000000000007 valid=1 exit=1",
                              "pmu-red": b"0x8000000000000007 valid=1 exit=1",
                              "breakpoint-red": b"0x800000000000000f valid=1 exit=1",
                              "debug-red": b"0x8000000000000007 valid=1 exit=1"}[mode]
                    expected = rb"^Runtime " + runtime + rb" generation \d+: EFI_STATUS=" + status + rb"\r*$"
                    send(b"efi run --runtime " + runtime + b" " + path)
                else:
                    line, expected = steps[step + 1]
                    send(line)
                step += 1
        raise RuntimeError(f"timed out during boot media step {step}")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        process.stdin.close()
        process.stdout.close()


if __name__ == "__main__":
    run(sys.argv[1], sys.argv[2], sys.argv[3:])
