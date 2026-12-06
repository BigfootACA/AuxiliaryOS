#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot the F2FS write test on a fresh Linux image, then check it offline."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess


def run(args, log, accepted=(0,), timeout=180):
    with log.open("wb") as stream:
        p = subprocess.run(args, stdout=stream, stderr=subprocess.STDOUT,
                           stdin=subprocess.DEVNULL, timeout=timeout)
    if p.returncode not in accepted:
        raise RuntimeError(f"{args[0]} exited {p.returncode}, see {log}")
    return log.read_text(errors="replace")


def verify(build, work):
    seed = work / "tree"
    seed.mkdir()
    (seed / "plain").write_bytes(bytes(8192))
    image = work / "fixture.img"
    with image.open("xb") as stream:
        stream.truncate(96 << 20)
    run(["mkfs.f2fs", "-q", "-f", "-O", "extra_attr,inode_checksum,flexible_inline_xattr",
         image], work / "mkfs.log")
    run(["sload.f2fs", "-f", seed, image], work / "sload.log", accepted=(0, 1))
    run(["fsck.f2fs", "-f", "--dry-run", image], work / "seed-fsck.log")
    dummy = work / "unused.img"
    with dummy.open("xb") as stream:
        stream.truncate(1 << 20)
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    cmdline = "loglevel=6 usb_gadget_functions=adb poweroff_after_test ktest_only=f2fs-write"
    output = run([os.environ.get("QEMU", "qemu-system-aarch64"),
                  "-machine", "virt,virtualization=off", "-accel", accel,
                  "-cpu", "host" if accel == "kvm" else "cortex-a72",
                  "-m", "512", "-smp", "2", "-nographic", "-monitor", "none",
                  "-no-reboot", "-nic", "none", "-kernel", build / "kernel.kern",
                  "-initrd", build / "test-initramfs.cpio",
                  "-drive", f"if=none,id=fixture,file={image},format=raw",
                  "-device", "virtio-blk-pci,drive=fixture",
                  "-drive", f"if=none,id=dummy,file={dummy},format=raw",
                  "-device", "virtio-blk-pci,drive=dummy", "-append", cmdline],
                 work / "guest.log", timeout=300)
    totals = re.search(r"ktest: (\d+) passed, 0 failed", output)
    if ("ktest: finished f2fs-write in " not in output or
            not totals or int(totals[1]) < 10):
        raise RuntimeError(f"guest checks incomplete, see {work / 'guest.log'}")
    report = run(["fsck.f2fs", "-f", "--dry-run", image], work / "guest-fsck.log")
    if "[Fail" in report or "[ASSERT" in report or "other corrupted bugs" not in report:
        raise RuntimeError(f"fsck reported an inconsistent image, see {work / 'guest-fsck.log'}")
    actual = dumped_digest(image, work / "dump")
    expected = hashlib.sha256()
    pattern = bytes((n * 19 + 7) & 255 for n in range(4096))
    for index in range(2049):
        expected.update(pattern if index in (1, 2048) else bytes(4096))
    if actual != expected.hexdigest():
        raise RuntimeError(f"dumped file SHA-256 {actual}, expected {expected.hexdigest()}")
    print(f"{totals[0]}, fsck clean, SHA-256 {actual}")


def dumped_digest(image, dump):
    dump.mkdir()
    # sload assigns inode 4 to the only file in this fresh filesystem.
    with (dump / "dump.log").open("wb") as log:
        subprocess.run(["dump.f2fs", "-i", "4", image], cwd=dump, input=b"Y\n",
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=180)
    with (dump / "lost_found" / "plain").open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("work", type=Path, help="new evidence directory on the run disk")
    options = parser.parse_args()
    options.work.mkdir(parents=True, exist_ok=False)
    verify(options.build.resolve(), options.work.resolve())
