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
import tempfile


BLOCK_SIZE = 4096
PARTITION_START = 2048
OLD_BLOCKS = 32768
GROWN_BLOCKS = 49152
SHRUNK_BLOCKS = 20480
FS_IOC_FIEMAP = 0xC020660B


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def root(*args, **kwargs):
    return run("sudo", "-n", *args, **kwargs)


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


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


def make_image(work):
    image = work / "initial.img"
    image.touch()
    os.truncate(image, OLD_BLOCKS * BLOCK_SIZE)
    run("mkfs.f2fs", "-f", "-q", image)
    mountpoint = work / "mnt"
    mountpoint.mkdir()
    seed = work / "seed"
    pattern = hashlib.sha256(b"F2FS tail resize fixture").digest() * 32768
    with seed.open("wb") as output:
        for _ in range(72):
            output.write(pattern)
    root("mount", "-t", "f2fs", "-o", "loop,noatime", image, mountpoint)
    try:
        payload = mountpoint / "payload"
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


def boot(qemu, kernel, disk, phase, log):
    with log.open("wb") as output:
        run("aux-slot", "timeout", "180", qemu, "-machine", "virt", "-accel", "kvm", "-cpu", "host",
            "-smp", "2", "-m", "512", "-nographic", "-no-reboot", "-kernel", kernel,
            "-drive", f"file={disk},if=none,format=raw,id=fixture",
            "-device", "virtio-blk-pci,drive=fixture", "-append",
            f"loglevel=6 kernel_only_test usb_gadget_functions=adb driver_selftest=f2fs-resize,{phase}",
            stdout=output, stderr=subprocess.STDOUT)
    output = log.read_text(errors="replace")
    if f"driver_selftest=f2fs-resize,{phase}" not in output or \
            "selftest summary: 2 passed, 0 failed" not in output:
        raise RuntimeError(f"guest check failed, see {log}")


def check_image(work, disk, blocks, expected_hash, log):
    image = work / "result.img"
    run("dd", f"if={disk}", f"of={image}", "bs=1M", "skip=1",
        f"count={blocks * BLOCK_SIZE // (1 << 20)}", "conv=sparse", "status=none")
    dump = work / f"dump-{blocks}"
    dump.mkdir()
    with log.open("wb") as output:
        run("fsck.f2fs", "--dry-run", "-f", image, stdout=output, stderr=subprocess.STDOUT)
        run("dump.f2fs", "-r", "-f", "-o", dump, image, stdout=output, stderr=subprocess.STDOUT)
    payloads = list(dump.rglob("payload"))
    if len(payloads) != 1 or digest(payloads[0]) != expected_hash:
        raise RuntimeError(f"payload digest changed after resize to {blocks} blocks")
    print(f"{blocks} blocks, payload SHA-256 {expected_hash}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--logs", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    args = parser.parse_args()
    args.logs.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="f2fs-", dir=args.scratch.resolve()) as scratch:
        work = Path(scratch)
        disk, expected_hash = make_image(work)
        for phase, blocks in (("grow", GROWN_BLOCKS), ("shrink", SHRUNK_BLOCKS)):
            boot(args.qemu, args.kernel.resolve(), disk, f"f2fs-resize-{phase}",
                 args.logs / f"f2fs-resize-{phase}.log")
            check_image(work, disk, blocks, expected_hash,
                        args.logs / f"f2fs-resize-{phase}-fsck.log")
        # Recover a guest with the smaller, already committed filesystem.
        sectors = SHRUNK_BLOCKS * (BLOCK_SIZE // 512)
        run("sfdisk", "--quiet", "-N", "1", disk, input=f"start={PARTITION_START}, size={sectors}\n",
            text=True)
        boot(args.qemu, args.kernel.resolve(), disk, "f2fs-resize-verify",
             args.logs / "f2fs-resize-verify.log")


if __name__ == "__main__":
    main()
