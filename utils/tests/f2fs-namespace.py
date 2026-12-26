#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Change F2FS names in the guest on mkfs.f2fs images, then fsck and read them back."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import os
from pathlib import Path
import shutil
import struct
import sys

spec = importlib.util.spec_from_file_location("recovery", Path(__file__).with_name("f2fs-recovery.py"))
recovery = importlib.util.module_from_spec(spec)
spec.loader.exec_module(recovery)

ANDROID = "extra_attr,inode_checksum,flexible_inline_xattr"
PROFILES = {
    "default": [],
    "android": ["-O", ANDROID],
    "casefold": ["-O", ANDROID + ",casefold", "-C", "utf8"],
    "compress": ["-O", "extra_attr,compression"],
}
CASES = {
    "inline": ("default", "android"),
    "lookup": ("default", "android"),
    "replace": ("default", "android"),
    "grow": ("default", "android", "casefold"),
    "many": ("android",),
    "orphan": ("default", "android"),
    "tail": ("default", "android"),
    "compressed": ("compress",),
    "xattr": ("android",),
}
# Names a set, and the cases too slow to run unless asked for.
COUNTS = {"grow": 70, "many": 1500}
ON_REQUEST = {"many"}
SIZES = {"orphan": 64 << 20}
# Cases whose image starts with a directory the host filled.
TREES = {"lookup": ("deep", "f%04d", 1286)}


def build_initramfs(work):
    binary = work / "init"
    recovery.run([os.environ.get("CC", "aarch64-linux-gnu-gcc"), "-static", "-O2", "-Wall",
                  "-Wextra", "-Werror", str(Path(__file__).with_name("f2fs-namespace-init.c")),
                  "-o", str(binary)])
    initramfs = work / "initramfs.cpio"
    initramfs.write_bytes(recovery.cpio_newc([("init", 0o100755, binary.read_bytes())]))
    return initramfs


def fold_root(image):
    img = recovery.F2fsImage(image)
    _, _, block = img.nat_lookup(img.root_ino)
    raw = bytearray(img.read(block * recovery.BLOCK, recovery.BLOCK))
    recovery.put32(raw, 80, recovery.le32(raw, 80) | 0x40000000)
    recovery.refresh_inode_checksum(img, raw)
    img.write(block * recovery.BLOCK, raw)


def boot(build, initramfs, image, log, extra):
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    output = recovery.run([
        os.environ.get("QEMU", "qemu-system-aarch64"),
        "-machine", "virt,virtualization=off", "-accel", accel,
        "-cpu", "host" if accel == "kvm" else "cortex-a72",
        "-m", "1024", "-smp", "2", "-nographic", "-monitor", "none",
        "-no-reboot", "-nic", "none", "-kernel", str(build / "kernel.kern"),
        "-initrd", str(initramfs),
        "-drive", f"if=none,id=fixture,file={image},format=raw,cache=unsafe",
        "-device", "virtio-blk-pci,drive=fixture",
        "-append", f"console=ttyAMA0 loglevel=4 rdinit=/init panic=-1 usb_gadget_functions=adb {extra}",
    ], log, timeout=int(os.environ.get("F2FS_NAMESPACE_TIMEOUT", "14400")))
    if "F2FS-NS-PASS" not in output:
        lines = [line for line in output.splitlines() if "F2FS-NS" in line or "f2fs" in line]
        raise RuntimeError(f"guest failed, see {log}\n" + "\n".join(lines[:20]))


def leave_tails(image):
    """Two files of 6000 bytes with junk in the rest of their last block."""
    names = ("partial", "grown")
    tree = image.with_suffix(".tree")
    tree.mkdir()
    for name in names:
        (tree / name).write_bytes(b"p" * 6000)
    recovery.run(["sload.f2fs", "-f", tree, image], accepted=(0, 1))
    shutil.rmtree(tree)
    img = recovery.F2fsImage(image)
    entries = recovery.root_entries(img)
    for name in names:
        inode = img.read(img.nat_lookup(entries[name])[2] * recovery.BLOCK, recovery.BLOCK)
        extra = recovery.inode_layout(inode)[0]
        where = recovery.le32(inode, 360 + extra + 4)
        data = bytearray(img.read(where * recovery.BLOCK, recovery.BLOCK))
        data[6000 - recovery.BLOCK:] = b"\xaa" * (2 * recovery.BLOCK - 6000)
        img.write(where * recovery.BLOCK, data)


def leave_xattr_junk(image):
    """Files whose inline xattr area the host filled: junk without the magic,
    a list with the magic whose first entry runs past the area, and one with a
    nameless index that only a search for the encryption context refuses."""
    tree = image.with_suffix(".tree")
    tree.mkdir()
    areas = {"junk": bytes(range(1, 201)),
             "broken": struct.pack("<II16xBBH", 0xF2F52011, 1, 1, 255, 0xFFFF),
             "hidden": struct.pack("<II16xBBH4x", 0xF2F52011, 1, 0, 1, 0)}
    for name in areas:
        (tree / name).write_text(name)
    recovery.run(["sload.f2fs", "-f", tree, image], accepted=(0, 1))
    shutil.rmtree(tree)
    img = recovery.F2fsImage(image)
    entries = recovery.root_entries(img)
    for name, content in areas.items():
        block = img.nat_lookup(entries[name])[2]
        inode = bytearray(img.read(block * recovery.BLOCK, recovery.BLOCK))
        size = recovery.inode_layout(inode)[1] * 4
        inode[4052 - size:4052] = content.ljust(size, b"\0")
        recovery.refresh_inode_checksum(img, inode)
        img.write(block * recovery.BLOCK, inode)


def load_compressed(image):
    """A compressed file long enough to need the first indirect node."""
    tree = image.with_suffix(".tree")
    tree.mkdir()
    with (tree / "packed").open("wb") as stream:
        for block in range(4096):
            stream.write(b"".join(bytes([(block * 7 + part) & 255]) * 256 for part in range(16)))
    recovery.run(["sload.f2fs", "-c", "-f", tree, image], accepted=(0, 1))
    shutil.rmtree(tree)
    img = recovery.F2fsImage(image)
    ino = recovery.root_entries(img)["packed"]
    inode = img.read(img.nat_lookup(ino)[2] * recovery.BLOCK, recovery.BLOCK)
    if not recovery.le32(inode, 80) & 4:
        raise RuntimeError("sload.f2fs left the file uncompressed")


def make_image(image, case, profile):
    with image.open("xb") as stream:
        stream.truncate(SIZES.get(case, 256 << 20))
    recovery.run(["mkfs.f2fs", "-q", "-f", "-U", recovery.UUID, *PROFILES[profile], image])
    if case == "tail":
        leave_tails(image)
    if case == "compressed":
        load_compressed(image)
    if case == "xattr":
        leave_xattr_junk(image)
    if case not in TREES:
        return
    folder, pattern, count = TREES[case]
    tree = image.with_suffix(".tree")
    (tree / folder).mkdir(parents=True)
    for index in range(count):
        (tree / folder / (pattern % index)).write_text(pattern % index)
    recovery.run(["sload.f2fs", "-f", tree, image], accepted=(0, 1))
    shutil.rmtree(tree)


def test(build, initramfs, work, case, profile):
    label = f"{case}-{profile}"
    image = work / f"{label}.img"
    try:
        make_image(image, case, profile)
        extra = f"f2fsns_case={case} f2fsns_count={COUNTS.get(case, 0)}"
        if profile == "casefold":
            fold_root(image)
            extra += " f2fsns_casefold"
        boot(build, initramfs, image, work / f"{label}-write.guest.log", extra + " f2fsns_mode=write")
        if "orphan_inodes" in recovery.fsck_clean(image, work / f"{label}.fsck.log"):
            raise RuntimeError("the unmounted volume still lists orphan inodes")
        boot(build, initramfs, image, work / f"{label}-verify.guest.log", extra + " f2fsns_mode=verify")
    except Exception as error:
        print(f"FAIL {label}: {error}", flush=True)
        return False
    image.unlink()
    print(f"PASS {label}: verified, fsck clean, verified after remount", flush=True)
    return True


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--case", action="append", choices=sorted(CASES))
    parser.add_argument("--profile", action="append", choices=sorted(PROFILES))
    parser.add_argument("--jobs", type=int, default=3)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    initramfs = build_initramfs(args.work)
    cases = args.case or [case for case in CASES if case not in ON_REQUEST]
    runs = [(case, profile) for case in cases for profile in CASES[case]
            if not args.profile or profile in args.profile]
    with ThreadPoolExecutor(args.jobs) as pool:
        passed = list(pool.map(lambda run: test(args.build, initramfs, args.work, *run), runs))
    return 0 if all(passed) else 1


if __name__ == "__main__":
    sys.exit(main())
