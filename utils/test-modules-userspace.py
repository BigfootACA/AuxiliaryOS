#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Drive module commands and the autoload service from the serial shell."""
import os
from pathlib import Path
import json
import re
import selectors
import socket
import subprocess
import time


root = Path(__file__).resolve().parent.parent
output = Path(os.environ.get("O", root / "build-codex/modules")).resolve()
qemu = os.environ.get("QEMU", "qemu-system-aarch64")
accel = subprocess.check_output([str(root / "utils/qemu-accel.sh"), qemu], text=True).strip()
machine = ["-machine", "virt,virtualization=off", "-accel", accel,
           "-cpu", "host" if accel == "kvm" else "cortex-a710",
           "-smp", "4", "-m", "512", "-display", "none", "-no-reboot",
           "-monitor", "none", "-device", "virtio-rng-pci",
           "-netdev", "user,id=net0", "-device", "i82559er,netdev=net0",
           "-device", "qemu-xhci,id=xhci", "-chardev", "null,id=usbserial"]
dtb = output / "module-tools.dtb"
with (output / "module-tools-config.log").open("wb") as log:
    subprocess.run([qemu, *machine, "-machine", f"dumpdtb={dtb}"], check=True,
                   stdout=log, stderr=log)
with (output / "module-tools-dtc.log").open("wb") as log:
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                   check=True, stdout=log, stderr=log)
subprocess.run(["fdtput", "-c", str(dtb), "/module-test"], check=True)
subprocess.run(["fdtput", "-t", "s", str(dtb), "/module-test", "compatible", "auxiliary,module-test"], check=True)

qmp_path = output / "module-tools.qmp"
qmp_path.unlink(missing_ok=True)
process = subprocess.Popen([qemu, *machine, "-qmp", f"unix:{qmp_path},server=on,wait=off",
                            "-dtb", str(dtb), "-kernel", str(output / "kernel.kern"),
                            "-initrd", str(output / "initramfs.cpio"),
                            "-append", "loglevel=7 rdinit=/bin/sh", "-serial", "stdio"],
                           stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
selector = selectors.DefaultSelector()
selector.register(process.stdout, selectors.EVENT_READ)
received = bytearray()
log = (output / "module-tools.log").open("wb")


def until(pattern, start=0, timeout=90):
    deadline = time.monotonic() + timeout
    while True:
        match = re.search(pattern, received[start:])
        if match:
            return match
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError(f"timeout waiting for {pattern!r}")
        if not selector.select(remaining):
            continue
        data = os.read(process.stdout.fileno(), 65536)
        if not data:
            raise AssertionError(f"QEMU exited while waiting for {pattern!r}")
        received.extend(data)
        log.write(data)
        log.flush()


def command(text, status=0):
    start = len(received)
    separator = " " if text.rstrip().endswith("&") else "; "
    process.stdin.write((text + separator + "echo KMOD_STATUS:$?\n").encode())
    process.stdin.flush()
    match = until(rb"KMOD_STATUS:([0-9]+)\r?\n", start)
    assert int(match.group(1)) == status, text
    return bytes(received[start:])


def add_usb_device():
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(10)
        client.connect(str(qmp_path))
        stream = client.makefile("rwb", buffering=0)
        assert "QMP" in json.loads(stream.readline())
        for request in ({"execute": "qmp_capabilities"},
                        {"execute": "device_add", "arguments": {
                            "driver": "usb-serial", "id": "module-usb-device", "bus": "xhci.0",
                            "chardev": "usbserial", "always-plugged": True}}):
            stream.write(json.dumps(request).encode() + b"\n")
            while True:
                reply = json.loads(stream.readline())
                assert "error" not in reply, reply
                if "return" in reply:
                    break
        stream.close()


try:
    until(rb" [#$] ")
    assert b"loaded e100 " in received
    assert b"loaded module-base " in received
    command("modprobe --watch &")
    until(rb"modprobe: ready")
    assert b"module-usb" not in command("lsmod")
    start = len(received)
    add_usb_device()
    until(rb"loaded module-usb ", start)
    command("modprobe module-user")
    assert b"module-base" in command("lsmod")
    command("rmmod module-base", 1)
    command("rmmod module-user")
    command("rmmod module-base")
    for entry in ("insmod /lib/modules/module-base.ko", "modprobe module-base",
                  'modprobe "of:NtestT<NULL>Cauxiliary,module-test"'):
        command(entry + " label=bad", 1)
        command(entry + " module_test_data=23 enabled=y label=module")
        command("rmmod module-base")
    command("insmod /lib/modules/module-missing.ko", 1)
    assert b"e100" in command("lsmod")
    command("rmmod e100", 1)
    process.stdin.write(b"poweroff\n")
    process.stdin.flush()
    process.wait(timeout=30)
    assert process.returncode == 0
    assert not re.search(rb"PANIC|Unhandled CPU Exception", received)
    print("PASS module commands: insmod, rmmod, lsmod, modprobe, dependencies, busy refusal and DT/PCI/USB autoload")
finally:
    if process.poll() is None:
        process.kill()
        process.wait()
    selector.close()
    log.close()
    qmp_path.unlink(missing_ok=True)
