#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run the normal init path and verify peer shutdown before a panic delay."""
import argparse
import os
from pathlib import Path
import subprocess
from qemu_env import capture_guest_cpu, default_guest_cpu

REQUESTED_CPU = capture_guest_cpu()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--case", choices=("panic", "concurrent", "watchdog", "cpu-limit"),
                        default="panic")
    args = parser.parse_args()
    selector = {"panic": "panic-smp", "concurrent": "panic-concurrent",
                "watchdog": "panic-watchdog", "cpu-limit": "panic-smp"}[args.case]
    reason = {"panic": "deliberate SMP panic test",
              "concurrent": "deliberate concurrent SMP panic test",
              "watchdog": "deliberate watchdog pretimeout panic test",
              "cpu-limit": "CPU count exceeds 64-bit IPI mask"}[args.case]
    args.output.mkdir(parents=True, exist_ok=True)
    qemu = os.environ.get("QEMU", "qemu-system-aarch64")
    accel = os.environ.get("QEMU_ACCEL") or "kvm"
    machine = [qemu, "-machine", "virt,virtualization=off",
               "-accel", accel,
               "-cpu", default_guest_cpu(accel, REQUESTED_CPU),
               "-smp", "4", "-m", "1024", "-display", "none",
               "-device", "virtio-rng-pci"]
    dtb = args.output / "smp4.dtb"
    with (args.output / "dtb.log").open("wb") as report:
        subprocess.run(machine + ["-machine", f"dumpdtb={dtb}"],
                       stdout=report, stderr=subprocess.STDOUT, check=True,
                       timeout=15)
        subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                       stdout=report, stderr=subprocess.STDOUT, check=True,
                       timeout=15)
        if args.case == "cpu-limit":
            # Populate discovery past the IPI limit without running 65 vCPUs.
            cells = int(subprocess.check_output(
                ["fdtget", "-t", "u", str(dtb), "/cpus", "#address-cells"],
                text=True, timeout=15).strip())
            if cells not in (1, 2):
                raise RuntimeError("unexpected CPU reg cell count")
            for index in range(4, 65):
                node = f"/cpus/cpu@{index:x}"
                for options in (["-c", node],
                                ["-t", "s", node, "device_type", "cpu"],
                                ["-t", "s", node, "compatible", "arm,arm-v8"],
                                ["-t", "x", node, "reg"] +
                                ["0"] * (cells - 1) + [f"{index:x}"]):
                    subprocess.run(["fdtput", str(dtb)] + options,
                                   stdout=report, stderr=subprocess.STDOUT,
                                   check=True, timeout=15)
    serial = args.output / "serial.log"
    with (args.output / "qemu.log").open("wb") as report:
        process = subprocess.Popen(machine + [
            "-no-reboot", "-monitor", "none", "-dtb", str(dtb),
            "-kernel", str(args.kernel), "-serial", f"file:{serial}",
            "-append", "loglevel=6 usb_gadget_functions=adb panic=2 "
            f"driver_selftest={selector}",
        ], stdout=report, stderr=subprocess.STDOUT)
        (args.output / "qemu.pid").write_text(f"{process.pid}\n")
        try:
            process.wait(timeout=45)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            raise
    text = serial.read_text(errors="replace")
    if args.case == "cpu-limit":
        markers = (f"PANIC: {reason}", "reboot in 2 seconds")
        if "Booting secondary CPU" in text or "init: starting" in text:
            raise RuntimeError("unsupported topology reached SMP startup or init")
    else:
        markers = (
            "init: starting /usr/bin/esysmgr",
            "panic: stopped 3/3 peer CPUs before the reboot delay",
            "panic-smp-test: 3 peers halted before panic diagnostics",
            f"PANIC: {reason}",
            "reboot in 2 seconds",
            "panic-smp-test: peers stayed halted through the reboot delay",
        )
    if process.returncode:
        raise RuntimeError(f"QEMU exited with {process.returncode}")
    positions = [text.find(marker) for marker in markers]
    if min(positions) < 0 or positions != sorted(positions):
        raise RuntimeError(
            "required init, shutdown, panic or delay markers missing or out of order")
    if text.count("PANIC:") != 1:
        raise RuntimeError("more than one CPU printed panic diagnostics")
    if args.case == "watchdog":
        marker = "panic-smp-test: watchdog pretimeout with 3 peers running"
        if not 0 <= text.find(marker) < positions[1]:
            raise RuntimeError("pretimeout callback did not run with live peers")
    if any(marker in text for marker in (
        "panic-smp-test: only", "Catch unhandled exception",
        "ran during the reboot delay",
        "more than one panic owner", "concurrent panic barrier was not reached",
        "faulted at", "recursive exception", "panic reboot failed",
    )):
        raise RuntimeError("panic produced a secondary fault or failed to stop peers")
    if args.case == "cpu-limit":
        print("PASS: unsupported CPU count rejected before SMP startup; clean reset")
    else:
        print(f"PASS: SMP4 {args.case}: peers halted before the panic delay; no secondary fault")


if __name__ == "__main__":
    main()
