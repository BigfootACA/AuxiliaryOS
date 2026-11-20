#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot KIFS_BUILTIN=n and verify the ramdisk userspace source."""

import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
from qemu_env import capture_guest_cpu, default_guest_cpu

TOPDIR = Path(__file__).resolve().parent.parent
REQUESTED_CPU = capture_guest_cpu()
OUTPUT = Path(os.environ.get("O", TOPDIR)).resolve()
QEMU = os.environ.get("QEMU", "qemu-system-aarch64")
ACCEL = os.environ.get("QEMU_ACCEL") or subprocess.check_output(
    [str(TOPDIR / "utils/qemu-accel.sh"), QEMU], text=True).strip()
CPU = default_guest_cpu(ACCEL, REQUESTED_CPU)


def configured_external():
    text = (OUTPUT / "include/config/auto.conf").read_text()
    return "CONFIG_KIFS_BUILTIN=y" not in text.splitlines()


def machine(cpus):
    return [
        QEMU, "-machine", os.environ.get("QEMU_MACHINE", "virt,virtualization=off"),
        "-accel", ACCEL, "-cpu", CPU, "-smp", str(cpus), "-m", "512M",
        "-display", "none", "-monitor", "none", "-no-reboot",
        "-device", "virtio-rng-pci",
    ]


def make_dtb(directory, cpus):
    dtb = directory / f"external-smp{cpus}.dtb"
    command = machine(cpus) + ["-machine", f"dumpdtb={dtb}"]
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL)
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                   check=True, stderr=subprocess.DEVNULL)
    return dtb


def boot(directory, cpus, initrd):
    name = f"external-smp{cpus}" if initrd else "external-missing-ramdisk"
    command = machine(cpus) + ["-dtb", str(make_dtb(directory, cpus)),
                "-kernel", str(OUTPUT / "kernel.kern"),
                "-append", "loglevel=6 usb_gadget_functions=adb",
                "-serial", "stdio"]
    if initrd:
        command += ["-initrd", str(OUTPUT / "initramfs.cpio")]
    data = bytearray()
    with (directory / f"{name}.log").open("wb") as log, \
            (directory / f"{name}.qemu.log").open("wb") as error:
        guest = subprocess.Popen(command, stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=error)

        def receive(marker, timeout=90):
            end = time.monotonic() + timeout
            while marker not in data:
                if time.monotonic() >= end or guest.poll() is not None:
                    raise RuntimeError(f"{name}: did not reach {marker!r}")
                if select.select([guest.stdout], [], [], .2)[0]:
                    chunk = os.read(guest.stdout.fileno(), 65536)
                    data.extend(chunk)
                    log.write(chunk)
                    log.flush()

        def send(line):
            guest.stdin.write(line.encode() + b"\n")
            guest.stdin.flush()

        try:
            receive(b"Command line: ")
            if not initrd:
                receive(b"kifs: no ramdisk is available for the userspace source")
                receive(b"initialize kernel root failed")
                if b"kernel boot completed" in data:
                    raise RuntimeError(f"{name}: boot continued without a ramdisk")
                print("PASS external-missing-ramdisk: clear mount failure", flush=True)
                return
            receive(b"kifs: indexed ", 60)
            receive(b"login: ", 60)
            send("root")
            receive(b"# ")
            send("test -x /bin/sh && test -x /kifs/bin/sh && "
                 "test -x /usr/bin/confctl && test -x /usr/bin/busmgr && test ! -e /usr/bin/ktest && "
                 "test ! -e /usr/bin/ktests && test -s /etc/passwd && "
                 "test -s /etc/motd && test -s /etc/adb/adb_keys && "
                 "printf 'KIFS_EXT_TREE_OK\\n' || printf 'KIFS_EXT_TREE_FAIL\\n'")
            receive(b"KIFS_EXT_TREE_OK", 30)
            if b"KIFS_EXT_TREE_FAIL" in data:
                raise RuntimeError(f"{name}: external userspace tree is incomplete")
            send("printf 'KIFS_EXT_DONE\\n'")
            receive(b"KIFS_EXT_DONE", 30)
            send("poweroff")
            receive(b"Powering off", 30)
            guest.wait(timeout=10)
            if guest.returncode:
                raise RuntimeError(f"{name}: QEMU exited with {guest.returncode}")
            if b"kifs: indexed " not in data or b"ramdisk at /userspace" not in data:
                raise RuntimeError(f"{name}: ramdisk source was not selected")
            print(f"PASS external-smp{cpus}: shell, text fallback, keys, no tests",
                  flush=True)
        finally:
            if guest.poll() is None:
                guest.terminate()
                try:
                    guest.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    guest.kill()
                    guest.wait()
            guest.stdin.close()
            guest.stdout.close()


def main():
    if not configured_external():
        raise SystemExit("build CONFIG_KIFS_BUILTIN=n before running this test")
    directory = Path(tempfile.mkdtemp(prefix="kifs-external-", dir=OUTPUT))
    print(f"KIFS external logs: {directory}", flush=True)
    for cpus in (1, 4):
        boot(directory, cpus, True)
    boot(directory, 1, False)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
