#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot AuxiliaryOS, run unmodified EFI Linux, and require a new Linux shell."""

import argparse
import os
import re
import selectors
import signal
import subprocess
import sys
import time
from handoff_diagnostics import capture_handoff, check_runtime_properties
from handoff_observer import HandoffObserver, capture_failure
from shell_proof import ShellProof


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--mode", choices=("dt", "acpi", "generated"), default="dt")
    parser.add_argument("--diagnostics", help="Capture the matching kernel's handoff trace before shutting down a failed VM")
    parser.add_argument("--usb", action="store_true", help="Require host USB readiness and native Linux access to both USB disks")
    parser.add_argument("--execution", choices=("el0", "el1"), default="el0")
    parser.add_argument("--minimal", action="store_true", help="Validate the PCI root without optional VirtIO endpoints")
    parser.add_argument("--timer-driver", action="store_true", help="Preload a real periodic IRQ driver and require its ExitBootServices cleanup")
    parser.add_argument("--target-level", type=int, choices=(1, 2))
    parser.add_argument("--gdb-socket")
    parser.add_argument("--kernel-elf")
    parser.add_argument("--runtime-properties", action="store_true", help="Require Linux to honor the runtime properties mask")
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("missing QEMU command")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()
    state = "login"
    deadline = time.monotonic() + args.timeout
    failure = None
    observer = None
    proof = ShellProof()
    shell_checks = []
    shell_check = None
    timer_start = 0
    handoff_start = 0
    identifier = None

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

    def start_linux(runtime):
        nonlocal state, handoff_start
        handoff_start = len(output)
        send(
            f"efi run --runtime {runtime} /efi/Linux.efi "
            "earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init "
            "'initrd=\\efi\\linux-initramfs.cpio' nokaslr usb_gadget_functions=adb "
            f"acpi={'off' if args.mode == 'dt' else 'force'}\n"
        )
        state = "handoff"

    try:
        if args.target_level:
            if not args.gdb_socket or not args.kernel_elf:
                raise RuntimeError('physical-level verification needs the matching ELF and GDB socket')
            observer = HandoffObserver(process, args.gdb_socket, args.kernel_elf, args.target_level, args.log + '.level.log')
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(timeout=0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if b"PANIC:" in output or b"Kernel panic" in output:
                    raise RuntimeError("the boot path panicked")
                if state == "login" and b" login:" in output:
                    send("root\n")
                    state = "shell"
                usb_ready = not args.usb or (
                    b"USB HID boot keyboard ready" in output and b"QEMU USB tablet ready" in output
                    and output.count(b"USB Mass Storage with 1 LUN(s)") >= 2
                )
                if state == "shell" and usb_ready and re.search(rb"(?:^|\n)[^\r\n]*[$#] ", output):
                    send(f"efi create --pages 4096 --execution {args.execution}\n")
                    state = "runtime"
                if state == "runtime":
                    pattern = rb"(?:^|\n)(\d+) generation=\d+ execution=" + args.execution.encode() + rb" state=live pages=4096 "
                    match = re.search(pattern, output)
                    if match:
                        identifier = match[1].decode()
                        if args.timer_driver:
                            timer_start = len(output)
                            send(f"efi run --runtime {identifier} /efi/timer-arch-driver.efi\n")
                            state = "timer-driver"
                        else:
                            start_linux(identifier)
                if state == "timer-driver":
                    segment = output[timer_start:]
                    loaded = re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=0x([0-9a-f]+) valid=(\d+) exit=(-?\d+)(?=\r?\n)", segment)
                    if loaded:
                        if int(loaded[1], 16) or loaded[2] != b"1" or loaded[3] != b"0" or b"EFI Timer resident driver ready" not in segment:
                            raise RuntimeError("resident Timer driver failed to start")
                        start_linux(identifier)
                if state == "handoff":
                    returned = re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=0x[0-9a-f]+ valid=\d+ exit=-?\d+(?=\r?\n)", output[handoff_start:])
                    if returned:
                        failure = "Linux EFI returned before the required handoff: " + returned[0].decode()
                        if observer is not None:
                            observer.close()
                            observer = None
                        if args.diagnostics:
                            capture_handoff(args.diagnostics, args.kernel_elf)
                        send("poweroff -f\n")
                        state = "failed"
                    elif b"EFI Linux shell ready" in output:
                        shell_checks = [
                            ("EFI-HANDOFF-COMMAND-BEGIN", None),
                            ("aarch64", 'test "$(uname -m)" = aarch64'),
                            ("EFI-HANDOFF-EFI-PASS", "test -d /sys/firmware/efi"),
                            ("EFI-HANDOFF-PROC-PASS", "grep -q '^processor' /proc/cpuinfo"),
                            ("EFI-HANDOFF-SMP-PASS", 'test "$(grep -c \'^processor\' /proc/cpuinfo)" -eq 4'),
                        ]
                        if args.mode != "dt":
                            pci_device = "0000:00:00.0" if args.minimal else "0000:00:01.0"
                            shell_checks.append((
                                "EFI-HANDOFF-ACPI-PASS",
                                "test -s /sys/firmware/acpi/tables/FACP && "
                                "test -s /sys/firmware/acpi/tables/DSDT && "
                                "test -s /sys/firmware/acpi/tables/APIC && "
                                "test -s /sys/firmware/acpi/tables/GTDT && "
                                "test -s /sys/firmware/acpi/tables/MCFG",
                            ))
                            shell_checks.append((
                                "EFI-HANDOFF-ACPI-DEVICES-PASS",
                                "test -d /sys/class/tty/ttyAMA0 && "
                                f"test -d /sys/bus/pci/devices/{pci_device}",
                            ))
                        if args.usb:
                            shell_checks.append((
                                "EFI-HANDOFF-USB-PASS",
                                "for attempt in 1 2 3 4 5; do "
                                "test -b /dev/sda && test -b /dev/sdb && break; sleep 1; done; "
                                "mkdir -p /mnt/usb-a /mnt/usb-b; "
                                "mount -t vfat /dev/sda /mnt/usb-a && "
                                "grep -qx EFI-HANDOFF-USB-DISK /mnt/usb-a/marker.txt && "
                                "mount -t vfat /dev/sdb /mnt/usb-b && "
                                "grep -qx EFI-HANDOFF-USB-DISK /mnt/usb-b/marker.txt",
                            ))
                        shell_checks.append(("EFI-HANDOFF-COMMAND-END", None))
                        state = "linux"
                if state == "linux":
                    if shell_check and proof.contains(output, shell_check + "-FAIL"):
                        raise RuntimeError("Linux shell check failed: " + shell_check)
                    if shell_check is None or proof.contains(output, shell_check):
                        if shell_checks:
                            shell_check, condition = shell_checks.pop(0)
                            send(proof.check(shell_check, condition))
                        else:
                            if args.runtime_properties:
                                if not args.diagnostics or not args.kernel_elf:
                                    raise RuntimeError("runtime properties verification needs diagnostics and the matching ELF")
                                print(check_runtime_properties(args.diagnostics, args.kernel_elf))
                            send("poweroff -f\n")
                            state = "shutdown"
                if process.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError(f"EFI handoff deadline expired during {state}")
        if failure:
            raise RuntimeError(failure)
        if b"EFI Linux shell ready" not in output:
            raise RuntimeError("missing actual new-system shell output: EFI Linux shell ready")
        for marker in (
            b"EFI-HANDOFF-COMMAND-BEGIN", b"aarch64", b"EFI-HANDOFF-EFI-PASS",
            b"EFI-HANDOFF-PROC-PASS", b"EFI-HANDOFF-SMP-PASS", b"EFI-HANDOFF-COMMAND-END",
        ):
            if not proof.contains(output, marker.decode()):
                raise RuntimeError(f"missing actual new-system shell output: {marker.decode()}")
        if args.mode != "dt":
            for marker in (b"EFI-HANDOFF-ACPI-PASS", b"EFI-HANDOFF-ACPI-DEVICES-PASS"):
                if not proof.contains(output, marker.decode()):
                    raise RuntimeError(f"missing actual ACPI acceptance: {marker.decode()}")
            inherited = re.search(rb"inherited ACPI source at 0x([0-9a-fA-F]+)", output)
            new_root = re.search(rb"ACPI: RSDP 0x([0-9a-fA-F]+)", output)
            if args.mode == "acpi" and (not inherited or not new_root or int(inherited[1], 16) == int(new_root[1], 16)):
                raise RuntimeError("Linux did not use the independently relocated AuxiliaryOS ACPI root")
            if args.mode == "generated":
                if inherited or not new_root or b"generated ARM ACPI source:" not in output:
                    raise RuntimeError("Linux did not receive ACPI generated from AuxiliaryOS platform resources")
        if args.usb and not proof.contains(output, "EFI-HANDOFF-USB-PASS"):
            raise RuntimeError("Linux did not mount and read both actual USB storage devices after handoff")
        if args.timer_driver and b"EFI Timer exit notification disabled source" not in output[handoff_start:]:
            raise RuntimeError("active Timer driver did not disable/unregister through ExitBootServices notification")
        if process.returncode != 0:
            raise RuntimeError(f"QEMU returned {process.returncode}")
        if observer is not None:
            observer.check()
        print(f"PASS: AuxiliaryOS EFI {args.mode} handoff entered and exercised an unmodified Linux shell")
        if args.timer_driver:
            print("PASS: active Timer Arch source disabled by ExitBootServices notification")
        return 0
    except BaseException:
        if observer is not None:
            observer.close()
        capture_failure(process, args.gdb_socket, args.kernel_elf, args.log + '.failure.gdb.log')
        raise
    finally:
        if observer is not None:
            observer.close()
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
    def cancelled(signum, _frame):
        raise SystemExit(f"EFI handoff cancelled by signal {signum}")

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
