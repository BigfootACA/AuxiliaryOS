#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Verify native GOP scanout after EBS in an already launched, retained VM."""

import argparse
import json
from pathlib import Path
import re
import socket
import time


def qmp(directory, command, arguments=None):
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(3)
        connection.connect(str(directory / "qmp.sock"))
        with connection.makefile("rb") as stream:
            if "QMP" not in json.loads(stream.readline()):
                raise RuntimeError("missing QMP greeting")
            for operation, values in (("qmp_capabilities", {}), (command, arguments or {})):
                connection.sendall(json.dumps({"execute": operation, "arguments": values}).encode() + b"\n")
                while True:
                    response = json.loads(stream.readline())
                    if "error" in response:
                        raise RuntimeError(str(response))
                    if "return" in response:
                        break
            return response["return"]


def pixel(path, x, y):
    with path.open("rb") as image:
        tokens = []
        while len(tokens) < 4:
            line = image.readline()
            if not line:
                raise RuntimeError("truncated QEMU screenshot header")
            tokens.extend(line.split(b"#", 1)[0].split())
        if len(tokens) != 4 or tokens[0] != b"P6" or tokens[3] != b"255":
            raise RuntimeError("unexpected QEMU screenshot format")
        width, height = map(int, tokens[1:3])
        if not 0 <= x < width or not 0 <= y < height:
            raise RuntimeError("QEMU screenshot has invalid dimensions")
        image.seek(3 * (y * width + x), 1)
        value = image.read(3)
        if len(value) != 3:
            raise RuntimeError("truncated QEMU screenshot pixels")
        return tuple(value)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--cpus", type=int, choices=(1, 4), required=True)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--mmu", choices=("on", "off"), default="on")
    parser.add_argument("--switch-regimes", action="store_true", help="Switch firmware and loader MMU contexts around boot services")
    parser.add_argument("--regression", action="store_true", help="Run the focused kernel suites and acknowledge their native GOP probe")
    args = parser.parse_args()
    directory = args.directory.resolve()
    deadline = time.monotonic() + args.timeout
    output = bytearray()
    phase = "regression" if args.regression else "login"
    acknowledged = False
    screenshot = directory / ("gop-regression.ppm" if args.regression else "framebuffer-after-ebs.ppm")
    with socket.socket(socket.AF_UNIX) as uart:
        uart.connect(str(directory / "uart.sock"))
        uart.settimeout(0.1)
        qmp(directory, "cont")
        with (directory / "console.log").open("wb", buffering=0) as log:
            while time.monotonic() < deadline:
                try:
                    data = uart.recv(65536)
                except socket.timeout:
                    data = None
                if data == b"":
                    break
                if data:
                    output.extend(data)
                    log.write(data)
                if any(marker in output for marker in (b"PANIC:", b"FAIL:", b"Unexpected kernel behavior")):
                    raise RuntimeError("guest reported a handoff failure; same VM retained")
                if phase == "login" and b"kernel login:" in output:
                    uart.sendall(b"root\n")
                    phase = "shell"
                    output.clear()
                elif phase == "shell" and re.search(rb"(?:^|\n)[^\r\n]*\$ ", output):
                    uart.sendall(b"efi create --pages 4096 --execution el0\n")
                    phase = "runtime"
                    output.clear()
                elif phase == "runtime":
                    match = re.search(rb"(?:^|\n)(\d+) generation=\d+ execution=el0 state=live pages=4096 ", output)
                    if match:
                        stem = "FramebufferSwitchHandoff" if args.switch_regimes else "FramebufferHandoff"
                        fixture = stem + ("Off" if args.mmu == "off" else "") + ".efi"
                        command = f"efi run --runtime {match[1].decode()} /efi/{fixture} {args.cpus}\n"
                        uart.sendall(command.encode())
                        phase = "handoff"
                        output.clear()
                if phase == "handoff" and re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=", output):
                    raise RuntimeError("EFI application returned before physical handoff; same VM retained")
                checkpoint = b"EFI GOP scanout ready" if args.regression else b"EFI_FRAMEBUFFER_HANDOFF_READY:"
                if not acknowledged and checkpoint in output:
                    scanout_deadline = time.monotonic() + 3
                    actual = None
                    while time.monotonic() < scanout_deadline:
                        qmp(directory, "screendump", {"filename": str(screenshot)})
                        actual = pixel(screenshot, 10, 10)
                        if actual == (17, 201, 83):
                            break
                    if actual != (17, 201, 83):
                        raise RuntimeError(f"post-EBS scanout pixel is {actual}, expected (17, 201, 83); same VM retained")
                    if args.regression:
                        qmp(directory, "send-key", {"keys": [{"type": "qcode", "data": "ret"}], "hold-time": 100})
                    else:
                        uart.sendall(b"c")
                    acknowledged = True
            else:
                status = qmp(directory, "query-status")
                raise RuntimeError(f"observation ended in {phase}; same VM retained: {status}")
    if args.regression:
        for suite in (
            "xHCI handoff", "display handoff", "display endpoint", "EFI display", "EFI execution", "kexec core",
            "EFI ARM64 CPU", "EFI ARM64 native", "ARM64 thread CPU", "EFI ARM64 exceptions",
            "pinned range", "range compaction", "pinned cache", "physical inventory", "ARM64 stage1", "EFI native alias",
        ):
            pattern = re.escape(suite.encode()) + rb" self test done: [1-9][0-9]* passed, 0 failed"
            if not re.search(pattern, output):
                raise RuntimeError(f"missing successful {suite} regression")
        if not acknowledged or b"Powering off" not in output:
            raise RuntimeError("missing actual native GOP acknowledgement or clean guest shutdown")
        print(f"PASS: SMP{args.cpus} xHCI, display, provider, EFI execution and kexec regressions with actual GOP scanout")
        return
    markers = (
        b"EFI_FRAMEBUFFER_HANDOFF_PASS: actual native scanout observed",
        b"EFI_ARM64_PENDING_MMU_PASS: simulated pre-EBS register readback",
        f"EFI_ARM64_PENDING_MMU_{args.mmu.upper()}_PASS: real EL1 registers match pending state".encode(),
        b"EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL1 saved TTBR0 and retained RS",
        f"EFI_ARM64_CPUS_OFF_PASS: {args.cpus - 1}".encode(),
    )
    if not acknowledged or any(marker not in output for marker in markers):
        raise RuntimeError("missing actual framebuffer, MMU, CPU-off or retained Runtime acceptance")
    if args.switch_regimes and b"EFI_ARM64_SWITCHED_CALL_PASS: firmware and loader contexts restored across EBS" not in output:
        raise RuntimeError("missing physical firmware-to-loader MMU restoration after EBS")
    warning = b"MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff"
    if output.count(warning) != 1:
        raise RuntimeError("pre-EBS MMU warning was not emitted exactly once")
    print(f"PASS: SMP{args.cpus} MMU-{args.mmu} native GOP PA survived EBS; screenshot pixel, real MMU, CPU-off and retained RS verified")


if __name__ == "__main__":
    try:
        run()
    except (OSError, RuntimeError, ValueError) as error:
        raise SystemExit(f"FAIL: {error}")
