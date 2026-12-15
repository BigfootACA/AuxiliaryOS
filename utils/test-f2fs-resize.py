#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

"""Exercise the kernel resize path on a disposable QEMU disk."""

import argparse
import fcntl
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


BLOCK_SIZE = 4096
PARTITION_START = 2048
OLD_BLOCKS = 32768
GROWN_BLOCKS = 49152
SHRUNK_BLOCKS = 20480
FS_IOC_FIEMAP = 0xC020660B
FS_IOC_ADD_ENCRYPTION_KEY = 0xC0506617
FS_IOC_SET_ENCRYPTION_POLICY = 0x800C6613


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def root(*args, **kwargs):
    return run("sudo", "-n", *args, **kwargs)


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def fixture_key(mountpoint, create):
    key = bytes(range(64))
    args = bytearray(struct.pack("<II32sIII7I", 2, 0, bytes(32), len(key), 0, 0, *([0] * 7)) + key)
    fd = os.open(mountpoint, os.O_DIRECTORY | os.O_RDONLY)
    try:
        fcntl.ioctl(fd, FS_IOC_ADD_ENCRYPTION_KEY, args, True)
    finally:
        os.close(fd)
    if create:
        vault = mountpoint / "vault"
        vault.mkdir(mode=0o755)
        fd = os.open(vault, os.O_DIRECTORY | os.O_RDONLY)
        try:
            policy = struct.pack("<BBBB4x16s", 2, 1, 4, 8, args[8:24])
            fcntl.ioctl(fd, FS_IOC_SET_ENCRYPTION_POLICY, policy)
        finally:
            os.close(fd)


def install_fixture_key(mountpoint, create=False):
    root("python3", Path(__file__).resolve(), "--fixture-key", mountpoint, "create" if create else "load")


def tail_extent(payload):
    count = 1024
    extent = bytearray(struct.pack("=QQIIII", 0, (1 << 64) - 1, 1, 0, count, 0) + bytes(56 * count))
    with payload.open("rb") as source:
        fcntl.ioctl(source, FS_IOC_FIEMAP, extent, True)
    mapped = struct.unpack_from("=I", extent, 20)[0]
    for i in range(mapped):
        logical, physical, length = struct.unpack_from("=QQQ", extent, 32 + i * 56)
        if physical + length > SHRUNK_BLOCKS * BLOCK_SIZE:
            return logical + length - BLOCK_SIZE
    raise RuntimeError("fixture payload has no mapped block past the shrink boundary")


def make_image(work, encrypted=False):
    image = work / "initial.img"
    image.touch()
    os.truncate(image, OLD_BLOCKS * BLOCK_SIZE)
    features = ["-O", "encrypt,extra_attr,flexible_inline_xattr"] if encrypted else []
    run("mkfs.f2fs", "-f", "-q", *features, image)
    mountpoint = work / "mnt"
    mountpoint.mkdir()
    seed = work / "seed"
    pattern = hashlib.sha256(b"F2FS tail resize fixture").digest() * 32768
    with seed.open("wb") as output:
        for _ in range(72):
            output.write(pattern)
    root("mount", "-t", "f2fs", "-o", "loop,noatime", image, mountpoint)
    try:
        if encrypted:
            install_fixture_key(mountpoint, create=True)
        payload = mountpoint / ("vault/payload" if encrypted else "payload")
        root("cp", "--reflink=never", "--sparse=never", seed, payload)
        retained = tail_extent(payload)
        if retained > 0:
            root("fallocate", "--punch-hole", "--offset", "0", "--length", str(retained), payload)
        end = retained + BLOCK_SIZE
        if end < payload.stat().st_size:
            root("truncate", "--size", str(end), payload)
        root("sync", "-f", mountpoint)
        if tail_extent(payload) != retained:
            raise RuntimeError("tail block moved while preparing the fixture")
        expected_hash = digest(payload)
    finally:
        root("umount", mountpoint)
    disk = work / "disk.img"
    disk.touch()
    sectors = GROWN_BLOCKS * (BLOCK_SIZE // 512)
    os.truncate(disk, (PARTITION_START + sectors + 2048) * 512)
    run("sfdisk", "--quiet", disk,
        input=f"label: gpt\nstart={PARTITION_START}, size={sectors}, name=aux-f2fs-resize-fixture\n",
        text=True)
    run("dd", f"if={image}", f"of={disk}", "bs=1M", "seek=1", "conv=notrunc,sparse", "status=none")
    return disk, expected_hash


def boot(qemu, kernel, initrd, disk, phase, log):
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    with log.open("wb") as output:
        run("aux-slot", "timeout", "180", qemu, "-machine", "virt", "-accel", accel,
            "-cpu", "host" if accel == "kvm" else "cortex-a72",
            "-smp", "2", "-m", "512", "-nographic", "-no-reboot", "-kernel", kernel,
            "-initrd", initrd,
            "-drive", f"file={disk},if=none,format=raw,id=fixture",
            "-device", "virtio-blk-pci,drive=fixture", "-append",
            f"loglevel=6 kernel_only_test usb_gadget_functions=adb driver_selftest=f2fs-resize,{phase}",
            stdout=output, stderr=subprocess.STDOUT)
    output = log.read_text(errors="replace")
    if f"driver_selftest=f2fs-resize,{phase}" not in output or \
            "selftest summary: 2 passed, 0 failed" not in output:
        raise RuntimeError(f"guest check failed, see {log}")


def check_image(work, disk, blocks, expected_hash, log, encrypted):
    image = work / "result.img"
    run("dd", f"if={disk}", f"of={image}", "bs=1M", "skip=1",
        f"count={blocks * BLOCK_SIZE // (1 << 20)}", "conv=sparse", "status=none")
    with log.open("wb") as output:
        run("fsck.f2fs", "--dry-run", "-f", image, stdout=output, stderr=subprocess.STDOUT)
    report = log.read_text(errors="replace")
    if "[Fail" in report or "[ASSERT" in report:
        raise RuntimeError(f"fsck reported an inconsistent image, see {log}")
    mountpoint = work / "mnt"
    root("mount", "-t", "f2fs", "-o", "loop,ro,norecovery", image, mountpoint)
    try:
        if encrypted:
            install_fixture_key(mountpoint)
        payload = mountpoint / ("vault/payload" if encrypted else "payload")
        actual = digest(payload)
    finally:
        root("umount", mountpoint)
    if actual != expected_hash:
        raise RuntimeError(f"payload digest changed after resize to {blocks} blocks")
    print(f"{blocks} blocks, payload SHA-256 {expected_hash}", flush=True)


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--fixture-key":
        fixture_key(Path(sys.argv[2]), sys.argv[3] == "create")
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--logs", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--encrypted", action="store_true")
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="f2fs-", dir=args.scratch.resolve()) as scratch:
        work = Path(scratch)
        directories = ("userspace", "userspace/bin", "userspace/etc", "userspace/lib")
        for directory in directories:
            (work / directory).mkdir(parents=True)
        initrd = work / "root.cpio"
        with initrd.open("wb") as output:
            run("cpio", "--create", "--quiet", "--format=newc", cwd=work, stdout=output,
                input=("\n".join(directories) + "\n").encode())
        disk, expected_hash = make_image(work, args.encrypted)
        for phase, blocks in (("grow", GROWN_BLOCKS), ("shrink", SHRUNK_BLOCKS)):
            boot(args.qemu, args.kernel.resolve(), initrd, disk, f"f2fs-resize-{phase}",
                 args.logs / f"f2fs-resize-{phase}.log")
            check_image(work, disk, blocks, expected_hash,
                        args.logs / f"f2fs-resize-{phase}-fsck.log", args.encrypted)
        # Recover a guest with the smaller, already committed filesystem.
        sectors = SHRUNK_BLOCKS * (BLOCK_SIZE // 512)
        run("sfdisk", "--quiet", "-N", "1", disk, input=f"start={PARTITION_START}, size={sectors}\n",
            text=True)
        boot(args.qemu, args.kernel.resolve(), initrd, disk, "f2fs-resize-verify",
             args.logs / "f2fs-resize-verify.log")


if __name__ == "__main__":
    main()
