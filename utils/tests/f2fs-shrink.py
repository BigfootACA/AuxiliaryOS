#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Shrink a Linux F2FS image and cut guest power at every block I/O step."""

import argparse
from contextlib import contextmanager
import fcntl
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import threading

BLOCK = 4096
OLD = 32768
TARGET = 20480
UUID = "3a725871-8540-4b39-aec7-2f487d2ab444"
FILES = ("plain", "large", "vault/payload", "fold/Example",
         "plain-tail", "fold/Tail")
TAIL_FILES = ("plain-tail", "fold/Tail")
FS_IOC_FIEMAP = 0xC020660B
FS_IOC_ADD_ENCRYPTION_KEY = 0xC0506617
FS_IOC_SET_ENCRYPTION_POLICY = 0x800C6613
DM_RAW = 0xD317


def default_key_block(data, block):
    result = bytearray(data)
    for index in range(len(result)):
        result[index] ^= (block + index * 17) & 0xff
    return bytes(result)


def super_geometry(image):
    superblock = read_at(image, 1024, 3072)
    return (struct.unpack_from("<I", superblock, 92)[0],
            struct.unpack_from("<Q", superblock, 36)[0])


def transform_main(image, skip_blocks=()):
    main, blocks = super_geometry(image)
    skip = {block for block in skip_blocks if block is not None}
    with image.open("r+b") as stream:
        for block in range(main, blocks):
            if block in skip:
                continue
            stream.seek(block * BLOCK)
            raw = stream.read(BLOCK)
            stream.seek(block * BLOCK)
            stream.write(default_key_block(raw, block))


def prepare_default_key_image(image, encrypted_block):
    transform_main(image, (encrypted_block,))


def plaintext_view(image, work, label, encrypted_block=None):
    view = work / f"{label}-view.img"
    run("cp", "--reflink=auto", "--sparse=always", image, view)
    transform_main(view, (encrypted_block,))
    return view


def run(*args, **kwargs):
    return subprocess.run(args, check=True, timeout=120, **kwargs)


def fixture_key(mount, create):
    key = bytes(range(64))
    args = bytearray(struct.pack("<II32sIII7I", 2, 0, bytes(32), len(key),
                                 0, 0, *([0] * 7)) + key)
    fd = os.open(mount, os.O_DIRECTORY | os.O_RDONLY)
    try:
        fcntl.ioctl(fd, FS_IOC_ADD_ENCRYPTION_KEY, args, True)
    finally:
        os.close(fd)
    if create:
        fd = os.open(mount / "vault", os.O_DIRECTORY | os.O_RDONLY)
        try:
            policy = struct.pack("<BBBB4x16s", 2, 1, 4, 8, args[8:24])
            fcntl.ioctl(fd, FS_IOC_SET_ENCRYPTION_POLICY, policy)
        finally:
            os.close(fd)


def key(mount, create=False):
    run("sudo", "-n", sys.executable, Path(__file__).resolve(), "--fixture-key",
        mount, "create" if create else "load")


@contextmanager
def mounted(image, mount, readonly):
    options = "loop,ro,norecovery" if readonly else "loop,noatime"
    run("sudo", "-n", "mount", "-t", "f2fs", "-o", options, image, mount)
    try:
        yield
    finally:
        run("sudo", "-n", "umount", mount)


def hash_file(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def hashes(mount):
    result = {name: hash_file(mount / name) for name in FILES}
    if hash_file(mount / "fold/eXAMPLE") != result["fold/Example"]:
        raise RuntimeError("casefolded lookup changed")
    if hash_file(mount / "fold/tail") != result["fold/Tail"]:
        raise RuntimeError("casefolded tail lookup changed")
    return result


def extents(path):
    count = 512
    buf = bytearray(struct.pack("=QQIIII", 0, (1 << 64) - 1, 1, 0, count, 0)
                    + bytes(56 * count))
    with path.open("rb") as stream:
        fcntl.ioctl(stream, FS_IOC_FIEMAP, buf, True)
    return [struct.unpack_from("=QQQ", buf, 32 + i * 56)
            for i in range(struct.unpack_from("=I", buf, 20)[0])]


def check_fs(image, log):
    with log.open("wb") as stream:
        run("fsck.f2fs", "-f", "--dry-run", image, stdin=subprocess.DEVNULL,
            stdout=stream, stderr=subprocess.STDOUT)
    report = log.read_text(errors="replace")
    if "[Fail" in report or "[ASSERT" in report or "other corrupted bugs" not in report:
        raise RuntimeError(f"fsck did not confirm a clean image, see {log}")


def read_at(image, offset, size):
    with image.open("rb") as stream:
        stream.seek(offset)
        return stream.read(size)


def seed_image(work, mount):
    image = work / "original.img"
    with image.open("xb") as stream:
        stream.truncate(OLD * BLOCK)
    # Make the sparse image visible to filesystems that reserve blocks on
    # allocation rather than at creation.
    run("fallocate", "--keep-size", f"--length={OLD * BLOCK}", image)
    with image.open("r+b") as stream:
        for offset in range(0, OLD * BLOCK, 1024 * 1024):
            stream.seek(offset)
            stream.write(b"\0" * 4096)
    run("mkfs.f2fs", "-q", "-f", "-U", UUID, "-C", "utf8",
        "-O", "encrypt,extra_attr,flexible_inline_xattr,inode_checksum,sb_checksum",
        image)
    pattern = hashlib.sha256(b"f2fs shrink fixture").digest() * 32768
    uid = os.getuid()
    with mounted(image, mount, False):
        run("sudo", "-n", "chown", str(uid), mount)
        (mount / "plain").write_bytes(b"plain data\n")
        with (mount / "large").open("wb") as stream:
            for _ in range(2):
                stream.write(pattern)
        (mount / "fold").mkdir()
        run("sudo", "-n", "chattr", "+F", mount / "fold")
        (mount / "fold/Example").write_bytes(b"casefold data\n")
        (mount / "vault").mkdir()
        key(mount, True)
        payload = mount / "vault/payload"
        with payload.open("wb") as stream:
            for _ in range(72):
                stream.write(pattern)
        target = TARGET * BLOCK
        payload_extents = extents(payload)
        if not payload_extents:
            raise RuntimeError("encrypted payload has no extents")
        logical, physical, length = payload_extents[-1]
        logical += length - BLOCK
        physical += length - BLOCK
        run("fallocate", "--punch-hole", "--offset", "0", "--length", str(logical), payload)
        os.truncate(payload, logical + BLOCK)
        if extents(payload) != [(logical, physical, BLOCK)]:
            raise RuntimeError("encrypted tail block did not retain its mapping")
        tail_pattern = hashlib.sha256(b"f2fs shrink non-FBE tail").digest() * 32768
        with (mount / "plain-tail").open("wb") as stream:
            stream.write(tail_pattern[:512 * 1024])
        with (mount / "fold/Tail").open("wb") as stream:
            stream.write(tail_pattern[:512 * 1024])
        target = TARGET * BLOCK
        tail_sources = {}
        for name in TAIL_FILES:
            candidates = [extent for extent in extents(mount / name)
                          if extent[1] + extent[2] > target]
            if not candidates:
                raise RuntimeError(f"{name} has no data block in removed tail")
            tail_sources[name] = candidates[0]
            print(f"tail source {name} extent {candidates[0]}", flush=True)
        expected = hashes(mount)
    check_fs(image, work / "original-fsck.log")
    sb = read_at(image, 1024, 3072)
    main = struct.unpack_from("<I", sb, 92)[0]
    segs = struct.unpack_from("<I", sb, 24)[0]
    sections, remainder = divmod(TARGET - main, segs * 512)
    if remainder:
        raise RuntimeError("fixture target must end on a section boundary")
    return (image, sections, expected, physical, read_at(image, physical, BLOCK),
            tail_sources)


def boot(build, work, image, sections, label, cut=0):
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    command = [os.environ.get("QEMU", "qemu-system-aarch64"),
               "-machine", "virt,virtualization=off", "-accel", accel,
               "-cpu", "host" if accel == "kvm" else "cortex-a72",
               "-smp", "2", "-m", "768", "-nographic", "-monitor", "none",
               "-no-reboot", "-nic", "none", "-kernel", build / "kernel.kern",
               "-initrd", build / "test-initramfs.cpio",
               "-drive", f"if=none,id=fixture,file={image},format=raw,cache=directsync",
               "-device", "virtio-blk-pci,drive=fixture",
               "-append", "loglevel=6 usb_gadget_functions=adb kernel_only_test "
               "driver_selftest=f2fs-shrink,f2fs-shrink-image "
               f"f2fs_shrink_sections={sections} f2fs_shrink_cut={cut}"]
    path = work / f"{label}.log"
    with path.open("w") as log, subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, errors="replace") as guest:
        timer = threading.Timer(150, guest.kill)
        timer.start()
        cut_seen = False
        result = None
        try:
            for line in guest.stdout:
                log.write(line)
                if cut and f"F2FS shrink cut {cut}" in line:
                    cut_seen = True
                    guest.kill()
                    break
                match = re.search(r"F2FS shrink result blocks=(\d+) steps=(\d+)", line)
                if match:
                    result = tuple(int(n) for n in match.groups())
            status = guest.wait()
        finally:
            timer.cancel()
    if cut_seen and status == -9:
        return
    if not cut and not status and result:
        return result
    raise RuntimeError(f"guest did not complete {label}, see {path}")


def inspect(image, mount, work, log, expected, blocks, physical, ciphertext,
            tail_sources):
    primary = read_at(image, 1024, 3072)
    secondary = read_at(image, BLOCK + 1024, 3072)
    if primary != secondary or struct.unpack_from("<Q", primary, 36)[0] != blocks:
        raise RuntimeError("geometry or superblock copies differ")
    probe = plaintext_view(image, work, f"{log.stem}-probe", None)
    with mounted(probe, mount, True):
        key(mount)
        (_, destination, length), = extents(mount / "vault/payload")
    view = plaintext_view(image, work, f"{log.stem}-final", destination // BLOCK)
    check_fs(view, log)
    with mounted(view, mount, True):
        key(mount)
        if hashes(mount) != expected:
            raise RuntimeError("file hashes changed after restart")
        if blocks == TARGET:
            target = TARGET * BLOCK
            for name, source in tail_sources.items():
                source_block = max(source[1], target)
                destinations = extents(mount / name)
                if any(extent[1] <= source_block < extent[1] + extent[2]
                       for extent in destinations):
                    raise RuntimeError(f"{name} tail data block did not move")
                print(f"tail destination {name} extents {destinations}", flush=True)
    if length != BLOCK or read_at(image, destination, BLOCK) != ciphertext:
        raise RuntimeError("encrypted block bytes changed")
    if blocks == TARGET and (destination == physical or destination >= TARGET * BLOCK):
        raise RuntimeError("encrypted block stayed in the removed tail")
    if read_at(image, destination, BLOCK) != ciphertext:
        raise RuntimeError("raw FBE ciphertext changed through default-key relocation")
    for name in ("plain", "fold/Example"):
        print(f"metadata-view sha256 {name} {expected[name]}")


def verify(build, work, only, skip_cuts):
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    tree = subprocess.check_output(["git", "rev-parse", "HEAD^{tree}"],
                                   text=True).strip()
    print(f"HEAD={head}\nTREE={tree}", flush=True)
    mount = work / "mnt"
    mount.mkdir()
    original, sections, expected, physical, ciphertext, tail_sources = seed_image(
        work, mount)
    image = work / "fixture.img"
    run("cp", "--reflink=auto", "--sparse=always", original, image)
    prepare_default_key_image(image, physical // BLOCK)
    blocks, steps = boot(build, work, image, sections, "shrink")
    if blocks != TARGET or not steps:
        raise RuntimeError("no geometry was published")
    os.truncate(image, blocks * BLOCK)
    inspect(image, mount, work, work / "shrink-fsck.log", expected, blocks,
            physical, ciphertext, tail_sources)
    print(f"normal shrink {OLD} -> {blocks} blocks, {steps} writes and flushes", flush=True)
    cuts = [] if skip_cuts else range(1, steps + 1) if only is None else [only]
    for cut in cuts:
        run("cp", "--reflink=auto", "--sparse=always", original, image)
        prepare_default_key_image(image, physical // BLOCK)
        boot(build, work, image, sections, f"cut-{cut}", cut)
        recovered, _ = boot(build, work, image, 0, f"recover-{cut}")
        if recovered not in (OLD, TARGET):
            raise RuntimeError("recovery chose a foreign geometry")
        if recovered == TARGET:
            os.truncate(image, recovered * BLOCK)
        inspect(image, mount, work, work / f"recover-{cut}-fsck.log",
                expected, recovered, physical, ciphertext, tail_sources)
        print(f"cut {cut}/{steps} recovered {recovered} blocks", flush=True)
    for name, digest in expected.items():
        print(f"{digest}  {name}")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--fixture-key":
        fixture_key(Path(sys.argv[2]), sys.argv[3] == "create")
    else:
        parser = argparse.ArgumentParser(description=__doc__)
        parser.add_argument("build", type=Path)
        parser.add_argument("work", type=Path)
        parser.add_argument("--only-cut", type=int)
        parser.add_argument("--skip-cuts", action="store_true")
        args = parser.parse_args()
        args.work.mkdir(parents=True, exist_ok=False)
        verify(args.build.resolve(), args.work.resolve(), args.only_cut, args.skip_cuts)
