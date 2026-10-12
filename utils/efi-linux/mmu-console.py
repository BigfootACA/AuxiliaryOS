#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require actual EFI EBS, saved firmware MMU activation and independent RS."""

import argparse
import os
import re
import selectors
import subprocess
import time
from handoff_diagnostics import capture_handoff


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--cpus", type=int, choices=(1, 4), required=True)
    parser.add_argument("--mmu", choices=("on", "off"), default="on")
    parser.add_argument("--diagnostics", help="Capture handoff checkpoints if the EFI application returns")
    parser.add_argument("--kernel-elf", help="Matching ELF for the optional checkpoint capture")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()
    phase = "login"
    deadline = time.monotonic() + 90

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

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
                if b"PANIC:" in output or b"FAIL:" in output or b"Unexpected kernel behavior" in output:
                    raise RuntimeError("EFI MMU physical continuation failed")
                if phase == "login" and b"kernel login:" in output:
                    send("root\n")
                    phase = "shell"
                if phase == "shell" and re.search(rb"(?:^|\n)[^\r\n]*\$ ", output):
                    send("efi create --pages 4096 --execution el0\n")
                    phase = "runtime"
                if phase == "runtime":
                    match = re.search(rb"(?:^|\n)(\d+) generation=\d+ execution=el0 state=live pages=4096 ", output)
                    if match:
                        fixture = "MmuHandoff.efi" if args.mmu == "on" else "MmuHandoffOff.efi"
                        send(f"efi run --runtime {match[1].decode()} /efi/{fixture} {args.cpus}\n")
                        phase = "handoff"
                if phase == "handoff" and re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=", output):
                    if args.diagnostics:
                        capture_handoff(args.diagnostics, args.kernel_elf)
                    raise RuntimeError("EFI MMU application returned before physical continuation")
                if process.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError(f"EFI MMU handoff deadline expired during {phase}")
        if b"EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL1 saved TTBR0 and retained RS" not in output:
            raise RuntimeError("missing actual MMU-on firmware continuation marker")
        if b"EFI_ARM64_PENDING_MMU_PASS: simulated pre-EBS register readback" not in output:
            raise RuntimeError("missing simulated pending register verification")
        marker = f"EFI_ARM64_PENDING_MMU_{args.mmu.upper()}_PASS: real EL1 registers match pending state".encode()
        if marker not in output:
            raise RuntimeError("missing real EL1 pending-MMU restoration verification")
        warning = b"MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff"
        if output.count(warning) != 1:
            raise RuntimeError("pre-EBS MMU warning must appear exactly once despite repeated register writes")
        if f"EFI_ARM64_CPUS_OFF_PASS: {args.cpus-1}".encode() not in output:
            raise RuntimeError("missing actual post-handoff PSCI CPU-off verification")
        if process.returncode != 0:
            raise RuntimeError(f"QEMU returned {process.returncode}")
        print("PASS: actual EFI EBS restored firmware TTBR0 and exercised retained RS with MMU enabled")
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
        run()
    except (OSError, RuntimeError) as error:
        raise SystemExit(f"FAIL: {error}")
