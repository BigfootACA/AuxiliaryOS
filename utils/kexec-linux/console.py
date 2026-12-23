#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require native kexec ABI tests and a new unmodified Linux kernel shell."""

import argparse
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import time
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'efi-linux'))
from handoff_observer import HandoffObserver


def stop(child):
    if child is None or child.poll() is not None:
        return
    child.terminate()
    try:
        child.wait(timeout=5)
    except subprocess.TimeoutExpired:
        child.kill()
        child.wait(timeout=5)


def diagnostics(directory, executable):
    commands = directory / "failure.gdb"
    commands.write_text(
        "set pagination off\nset confirm off\nset style enabled off\n"
        f"target remote {directory / 'gdb.sock'}\n"
        "info registers\nthread apply all bt 24\ndetach\nquit\n"
    )
    with (directory / "failure-gdb.log").open("wb") as log:
        debugger = subprocess.Popen(
            ["gdb", "-batch", "-nx", "-q", str(executable), "-x", str(commands)],
            stdout=log, stderr=subprocess.STDOUT,
        )
        try:
            debugger.wait(timeout=15)
        finally:
            stop(debugger)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", required=True, type=Path)
    parser.add_argument("--api", required=True, choices=("file", "raw"))
    parser.add_argument("--cpus", required=True, type=int)
    parser.add_argument("--usb", action="store_true")
    parser.add_argument("--kernel-elf", required=True, type=Path)
    parser.add_argument("--linux-elf", required=True, type=Path)
    parser.add_argument("--target-level", type=int, choices=(1, 2))
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("missing QEMU command")
    directory = args.directory.resolve()
    child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(child.stdout, selectors.EVENT_READ)
    output = bytearray()
    phase = "login"
    deadline = time.monotonic() + 180
    observer = None

    def send(text):
        child.stdin.write((text + "\n").encode())
        child.stdin.flush()

    # Boot services still write to this console, so a status ends in its own mark, not at a line end.
    def status(marker):
        match = re.search(marker + rb"=([0-9]+):END", output)
        return int(match[1]) if match else None

    try:
        if args.target_level:
            observer = HandoffObserver(child, directory / 'gdb.sock', args.kernel_elf, args.target_level, directory / 'level.log')
        with (directory / "serial.log").open("wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(timeout=0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if any(marker in output for marker in (b"PANIC:", b"Kernel panic", b"FAIL:", b"Unexpected kernel behavior")):
                    raise RuntimeError("the guest reported a failed assertion or kernel panic")
                # The getty and the shell name the host the issue banner shows.
                banner = re.search(rb"\nAuxiliaryOS [^\r\n]* \(([^()\r\n]+)\)\r*\n", output)
                host = re.escape(banner[1]) if banner else None
                if phase == "login" and host and re.search(rb"\n" + host + rb" login: ", output):
                    send("root")
                    phase = "shell"
                usb_ready = not args.usb or (
                    b"USB HID boot keyboard ready" in output and b"QEMU USB tablet ready" in output
                    and output.count(b"USB Mass Storage with 1 LUN(s)") >= 2
                )
                if phase == "shell" and usb_ready and re.search(rb"\n" + host + rb": [^\r\n]* # ", output):
                    send("kexec --help; echo KEXEC-HELP-STATUS=$?:END; kexec-test; echo KEXEC-ABI-STATUS=$?:END")
                    phase = "abi"
                if phase == "abi" and status(b"KEXEC-ABI-STATUS") is not None:
                    if status(b"KEXEC-ABI-STATUS") != 0 or b"KEXEC-ABI-PASS" not in output:
                        raise RuntimeError("the actual userspace kexec ABI regression failed")
                    if status(b"KEXEC-HELP-STATUS") != 0 or b"Usage: kexec [OPTION]... [KERNEL]" not in output:
                        raise RuntimeError("the native applet did not provide its actual long-option help")
                    api = "-s" if args.api == "file" else "-c"
                    send(
                        f"kexec /kexec/Image -l {api} --initrd=/kexec/initramfs.cpio "
                        "--append='earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init nokaslr acpi=off'; "
                        "echo KEXEC-LOAD-STATUS=$?:END"
                    )
                    phase = "load"
                if phase == "load" and status(b"KEXEC-LOAD-STATUS") is not None:
                    if status(b"KEXEC-LOAD-STATUS") != 0:
                        raise RuntimeError("the real Linux Image did not load")
                    send("kexec -lS; echo KEXEC-LOADED-STATUS=$?:END")
                    phase = "loaded"
                if phase == "loaded" and status(b"KEXEC-LOADED-STATUS") is not None:
                    if status(b"KEXEC-LOADED-STATUS") != 1:
                        raise RuntimeError("the staged image was not visible through the status ABI")
                    send("kexec --load --kexec-file-syscall -- /kexec/bad-image; echo KEXEC-BAD-STATUS=$?:END")
                    phase = "bad"
                if phase == "bad" and status(b"KEXEC-BAD-STATUS") is not None:
                    if status(b"KEXEC-BAD-STATUS") != 1:
                        raise RuntimeError("a malformed replacement did not fail normally")
                    send("kexec -lS; echo KEXEC-PRESERVED-STATUS=$?:END")
                    phase = "preserved"
                if phase == "preserved" and status(b"KEXEC-PRESERVED-STATUS") is not None:
                    if status(b"KEXEC-PRESERVED-STATUS") != 1:
                        raise RuntimeError("failed replacement lost the previously staged Linux image")
                    send("kexec-test --corrupt-source /kexec/Image; echo KEXEC-PATCH-STATUS=$?:END")
                    phase = "patch"
                if phase == "patch" and status(b"KEXEC-PATCH-STATUS") is not None:
                    if status(b"KEXEC-PATCH-STATUS") != 0 or b"KEXEC-SOURCE-PATCHED" not in output:
                        raise RuntimeError("the source file could not be rewritten after staging")
                    send("kexec -e; echo KEXEC-RETURNED-STATUS=$?:END")
                    phase = "handoff"
                if phase == "handoff":
                    if status(b"KEXEC-RETURNED-STATUS") is not None:
                        raise RuntimeError("native kexec returned instead of entering Linux")
                    if b"Linux version " in output and b"EFI Linux shell ready" in output:
                        checks = (
                            "echo KEXEC-LINUX-COMMAND-BEGIN; uname -s; uname -m; "
                            "test ! -d /sys/firmware/efi && echo KEXEC-LINUX-NATIVE-PASS; "
                            f"test \"$(grep -c '^processor' /proc/cpuinfo)\" -eq {args.cpus} && echo KEXEC-LINUX-SMP-PASS; "
                            "mkdir -p /mnt/block; mount -t vfat /dev/vda /mnt/block && "
                            "grep -qx KEXEC-BLOCK-DISK /mnt/block/marker.txt && echo KEXEC-LINUX-BLOCK-PASS; "
                        )
                        if args.usb:
                            checks += (
                                "for attempt in 1 2 3 4 5; do test -b /dev/sda && test -b /dev/sdb && break; sleep 1; done; "
                                "mkdir -p /mnt/usb-a /mnt/usb-b; mount -t vfat /dev/sda /mnt/usb-a && "
                                "mount -t vfat /dev/sdb /mnt/usb-b && "
                                "grep -qx KEXEC-USB-DISK /mnt/usb-a/marker.txt && "
                                "grep -qx KEXEC-USB-DISK /mnt/usb-b/marker.txt && echo KEXEC-LINUX-USB-PASS; "
                            )
                        send(checks + "echo KEXEC-LINUX-COMMAND-END; poweroff -f")
                        phase = "linux"
                if child.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError(f"observation deadline expired during {phase}")
        if child.returncode != 0:
            raise RuntimeError(f"QEMU exited with {child.returncode}")
        lines = output.replace(b"\r", b"").splitlines()
        for marker in (
            b"Linux", b"aarch64", b"KEXEC-LINUX-NATIVE-PASS",
            b"KEXEC-LINUX-SMP-PASS", b"KEXEC-LINUX-BLOCK-PASS", b"KEXEC-LINUX-COMMAND-BEGIN", b"KEXEC-LINUX-COMMAND-END",
        ):
            if marker not in lines:
                raise RuntimeError(f"missing actual native Linux acceptance output: {marker.decode()}")
        if args.usb and b"KEXEC-LINUX-USB-PASS" not in lines:
            raise RuntimeError("Linux did not mount and read both actual USB disks")
        for summary in (
            rb"native kexec core self test done: [1-9][0-9]* passed, 0 failed",
            rb"native boot FDT self test done: [1-9][0-9]* passed, 0 failed",
            rb"sysfs attribute self test done: [1-9][0-9]* passed, 0 failed",
            rb"file read guard self test done: [1-9][0-9]* passed, 0 failed",
        ):
            if not re.search(summary, output):
                raise RuntimeError("missing required kernel regression: " + summary.decode())
        print(f"PASS: native {args.api} kexec, {args.cpus} CPUs, separate load/exec, immutable snapshot and Linux block IO")
        if args.usb:
            print("PASS: native Linux reinitialized, mounted and read both actual USB storage devices")
        if observer is not None:
            observer.check()
        return 0
    except Exception:
        if observer is not None:
            observer.close()
        if child.poll() is None:
            executable = args.linux_elf if b"Linux version " in output else args.kernel_elf
            try:
                diagnostics(directory, executable)
            except (OSError, subprocess.SubprocessError) as error:
                print("Diagnostic capture: " + str(error), file=sys.stderr)
        raise
    finally:
        if observer is not None:
            observer.close()
        selector.close()
        stop(child)
        child.stdin.close()
        child.stdout.close()


if __name__ == "__main__":
    def cancelled(signum, _frame):
        raise SystemExit(f"native kexec test cancelled by signal {signum}")

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        sys.exit(run())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
