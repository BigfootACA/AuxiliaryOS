#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Change F2FS names in the guest on mkfs.f2fs images, then fsck and read them back."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import os
from pathlib import Path
import shutil
import sys

spec = importlib.util.spec_from_file_location("recovery", Path(__file__).with_name("f2fs-recovery.py"))
recovery = importlib.util.module_from_spec(spec)
spec.loader.exec_module(recovery)

ANDROID = "extra_attr,inode_checksum,flexible_inline_xattr"
PROFILES = {
    "default": [],
    "android": ["-O", ANDROID],
}
CASES = {
    "inline": ("default", "android"),
    "lookup": ("default", "android"),
    "replace": ("default", "android"),
}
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
    ], log, timeout=int(os.environ.get("F2FS_NAMESPACE_TIMEOUT", "3600")))
    if "F2FS-NS-PASS" not in output:
        lines = [line for line in output.splitlines() if "F2FS-NS" in line or "f2fs" in line]
        raise RuntimeError(f"guest failed, see {log}\n" + "\n".join(lines[:20]))


def make_image(image, case, profile):
    with image.open("xb") as stream:
        stream.truncate(1 << 30)
    recovery.run(["mkfs.f2fs", "-q", "-f", "-U", recovery.UUID, *PROFILES[profile], image])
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
        extra = f"f2fsns_case={case}"
        boot(build, initramfs, image, work / f"{label}-write.guest.log", extra + " f2fsns_mode=write")
        recovery.fsck_clean(image, work / f"{label}.fsck.log")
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
    parser.add_argument("--jobs", type=int, default=3)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    initramfs = build_initramfs(args.work)
    runs = [(case, profile) for case in args.case or CASES for profile in CASES[case]]
    with ThreadPoolExecutor(args.jobs) as pool:
        passed = list(pool.map(lambda run: test(args.build, initramfs, args.work, *run), runs))
    return 0 if all(passed) else 1


if __name__ == "__main__":
    sys.exit(main())
