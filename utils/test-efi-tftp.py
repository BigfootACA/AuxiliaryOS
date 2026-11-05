#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run on the build host through aux-slot; boot GRUB without a guest disk."""

import os
from pathlib import Path
import select
import shutil
import subprocess
import tempfile
import time


top = Path(__file__).resolve().parent.parent
out = Path(os.environ.get("O", top / "build-codex")).resolve()
kernel = Path(os.environ.get("EFI_TEST_KERNEL", out / "kernel.kern"))
initrd = Path(os.environ.get("EFI_TEST_INITRD", out / "initramfs.cpio"))
firmware = Path(os.environ.get("UEFI_CODE", "/usr/share/edk2/aarch64/QEMU_EFI.fd"))
qemu = os.environ.get("QEMU", "qemu-system-aarch64")
accel = subprocess.check_output([str(top / "utils/qemu-accel.sh"), qemu], text=True).strip()
cpu = "host" if accel == "kvm" else "cortex-a710"
logs = Path(tempfile.mkdtemp(prefix="efi-tftp.", dir=out))
print("logs:", logs, flush=True)
tftp = logs / "tftp"
slot = tftp / "aic-r26"
slot.mkdir(parents=True)
shutil.copyfile(kernel, slot / "kernel.efi")
root = logs / "initrd-root"
root.mkdir()
with initrd.open("rb") as source:
    subprocess.run(["cpio", "-id", "--quiet", "--no-absolute-filenames"],
                   cwd=root, stdin=source, check=True)
(root / "efi-tftp-check.py").write_text("""import sys
c=sys.call
f=c("file.open","/sys/firmware/fdt","r")
b=c("file.read",f,262144)
c("close",f)
assert b"GRUB network FDT proof" in b
print("EFI_TFTP_HANDOFF_PASS")
""")
with (slot / "payload-initramfs.cpio").open("wb") as target:
    subprocess.run(["sh", "-c", "find . -mindepth 1 | sort | cpio -o --quiet -H newc"],
                   cwd=root, stdout=target, check=True)

args = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
        "-cpu", cpu, "-smp", "1", "-m", "1024", "-display", "none",
        "-monitor", "none", "-no-reboot", "-bios", str(firmware), "-boot", "n",
        "-netdev", "user,id=net,net=192.168.0.0/24,host=192.168.0.80,"
        "dhcpstart=192.168.0.11,tftp=" + str(tftp) + ",bootfile=grubaa64.efi",
        "-device", "virtio-net-pci,netdev=net,romfile="]
with (logs / "dtb.log").open("wb") as log:
    subprocess.run(args + ["-machine", "dumpdtb=" + str(slot / "slot.dtb")],
                   stdout=log, stderr=log, check=True)
subprocess.run(["fdtput", "-t", "s", str(slot / "slot.dtb"), "/chosen",
                "auxiliaryos,network-proof", "GRUB network FDT proof"], check=True)
config = logs / "grub.cfg"
config.write_text("""set timeout=0
net_bootp
devicetree (tftp,192.168.0.80)/aic-r26/slot.dtb
linux (tftp,192.168.0.80)/aic-r26/kernel.efi bootserial=serial0 usb_gadget_functions=adb loglevel=6
initrd (tftp,192.168.0.80)/aic-r26/payload-initramfs.cpio
boot
""")
subprocess.run(["grub-mkstandalone", "-O", "arm64-efi", "--modules=efinet net tftp linux fdt normal",
                "-o", str(tftp / "grubaa64.efi"), "boot/grub/grub.cfg=" + str(config)], check=True)
pcap = logs / "tftp.pcap"
args += ["-object", "filter-dump,id=capture,netdev=net,file=" + str(pcap),
         "-serial", "stdio"]
(logs / "qemu-argv.txt").write_text("\n".join(args) + "\n")
proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
pending = b""
full = bytearray()


def receive(marker, timeout=180):
    global pending
    deadline = time.monotonic() + timeout
    while marker not in pending:
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not select.select([proc.stdout], [], [], max(0, remaining))[0]:
            raise TimeoutError(marker)
        data = os.read(proc.stdout.fileno(), 65536)
        if not data:
            raise RuntimeError("QEMU exited before " + repr(marker))
        log.write(data)
        full.extend(data)
        pending += data
    at = pending.index(marker) + len(marker)
    pending = pending[at:]


def send(command):
    proc.stdin.write(command.encode() + b"\n")
    proc.stdin.flush()


try:
    with (logs / "serial.log").open("wb", buffering=0) as log:
        receive(b"login:")
        send("root")
        receive(b" / # ")
        send("script -l py /efi-tftp-check.py")
        receive(b"\r\nEFI_TFTP_HANDOFF_PASS\r\n", 30)
        receive(b" / # ", 30)
        send("uname -n; poweroff")
        data = proc.communicate(timeout=30)[0]
        log.write(data)
        full.extend(data)
        assert proc.returncode == 0
    assert b"found fdt from config tables" in full
    assert b"loaded initrd from Linux EFI LoadFile2" in full
    assert b"open kernel device fs failed" not in full
    assert b"PANIC" not in full and b"Unhandled CPU Exception" not in full
    packets = pcap.read_bytes()
    for name in ["kernel.efi", "slot.dtb", "payload-initramfs.cpio"]:
        path = ("aic-r26/" + name).encode() + b"\0"
        assert b"\0\1" + path in packets or b"\0\1/" + path in packets, name
    print("PASS: GRUB fetched kernel, FDT and initrd over TFTP; no guest disk", flush=True)
finally:
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
