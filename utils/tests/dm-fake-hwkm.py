#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise wrapped dm-default-key data through a software virtio HWKM."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from qemu_env import capture_guest_cpu, default_guest_cpu

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

BLOCK = 4096
SIZE = 64 * 1024 * 1024
MAGIC = b"AUXHWKM1"
METADATA_RAW = bytes(range(64))
FILE_RAW = bytes(range(64, 128))
WRONG_RAW = bytes([0x80]) + bytes(range(1, 64))
KEK = hashlib.sha256(b"auxiliaryos fake hwkm test kek").digest()
REQUESTED_CPU = capture_guest_cpu()


def run(*args, **kwargs):
    return subprocess.run(args, check=True, timeout=180, **kwargs)


def wrap(raw):
    nonce = hashlib.sha256(b"auxiliaryos fake hwkm nonce" + raw).digest()[:12]
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    return MAGIC + nonce + AESGCM(KEK).encrypt(nonce, raw, MAGIC)


def crypt_block(raw, data, tweak):
    cipher = Cipher(algorithms.AES(raw), modes.XTS(tweak.to_bytes(16, "little")))
    encryptor = cipher.encryptor()
    return encryptor.update(data) + encryptor.finalize()


def build_image(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as stream:
        stream.truncate(SIZE)
    run("mkfs.f2fs", "-q", "-f", "-O", "extra_attr,inode_checksum,sb_checksum", str(path))
    data = path.read_bytes()
    if len(data) != SIZE:
        raise RuntimeError("mkfs.f2fs changed the fixture size")
    encrypted = bytearray(SIZE)
    for offset in range(0, SIZE, BLOCK):
        block = data[offset:offset + BLOCK]
        encrypted[offset:offset + BLOCK] = crypt_block(METADATA_RAW, block, offset // BLOCK)
    path.write_bytes(encrypted)


def expected_pattern(lba):
    return bytes(((index * 29 + 11) & 0xff) for index in range(BLOCK))


def check_written(image, lba, raw):
    with image.open("rb") as stream:
        stream.seek(lba * BLOCK)
        actual = stream.read(BLOCK)
    expected = crypt_block(raw, expected_pattern(lba), lba)
    if actual != expected:
        raise RuntimeError(f"guest ciphertext mismatch at LBA {lba}")


def fixture_text(scratch, skip):
    return "\n".join([
        "# TEST-ONLY synthetic fixture; never use production key material",
        "disk=vda",
        f"key={wrap(METADATA_RAW).hex()}",
        f"wrong_key={wrap(WRONG_RAW).hex()}",
        f"file_key={wrap(FILE_RAW).hex()}",
        f"raw_key={METADATA_RAW.hex()}",
        f"file_raw={FILE_RAW.hex()}",
        f"scratch_lba={scratch}",
        f"skip_lba={skip}",
        "",
    ])


def fixture_initramfs(build, work, scratch, skip):
    root = work / "fixture-root"
    path = root / "fixtures/dm-fake-hwkm"
    path.parent.mkdir(parents=True, mode=0o700)
    path.write_text(fixture_text(scratch, skip))
    path.chmod(0o600)
    extra = work / "fixture.cpio"
    with extra.open("wb") as archive:
        subprocess.run(["sh", "-c",
                        "find . -mindepth 1 -print0 | sort -z | cpio --null -o "
                        "--quiet -H newc --owner root:root"],
                       cwd=root, check=True, stdout=archive)
    initramfs = work / "test-initramfs.cpio"
    with initramfs.open("wb") as output:
        output.write((build / "test-initramfs.cpio").read_bytes())
        output.write(extra.read_bytes())
    return initramfs


def boot(build, work, image, initramfs):
    accel = os.environ.get("QEMU_ACCEL", "tcg")
    cpu = default_guest_cpu(accel, REQUESTED_CPU)
    qemu = os.environ.get("QEMU", "qemu-system-aarch64")
    scratch = SIZE // BLOCK - 1
    skip = scratch - 1
    cmdline = " ".join([
        "loglevel=6 usb_gadget_functions=adb kernel_only_test poweroff_after_test",
        "driver_selftest=dm-fake-hwkm",
    ])
    command = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
               "-cpu", cpu, "-smp", "2", "-m", "768", "-nographic",
               "-monitor", "none", "-no-reboot", "-nic", "none",
               "-kernel", str(build / "kernel.kern"),
               "-initrd", str(initramfs),
               "-drive", f"if=none,id=fixture,file={image},format=raw,cache=directsync",
               "-device", "virtio-blk-pci,drive=fixture", "-append", cmdline]
    log = work / "guest.log"
    with log.open("w") as output, subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, errors="replace") as guest:
        timer = threading.Timer(180, guest.kill)
        timer.start()
        try:
            for line in guest.stdout:
                output.write(line)
                if "Powering off" in line:
                    break
            status = guest.wait()
        finally:
            timer.cancel()
    text = log.read_text(errors="replace")
    match = re.search(r"dm fake HWKM self test: (\d+) passed, (\d+) failed", text)
    if status or not match or int(match.group(2)):
        raise RuntimeError(f"fake HWKM guest failed, see {log}")
    if "FAKE_HWKM_CIPHERTEXT" not in text:
        raise RuntimeError(f"fake HWKM guest did not report ciphertext checks, see {log}")
    check_written(image, scratch, METADATA_RAW)
    check_written(image, skip, FILE_RAW)
    print(f"dm fake HWKM passed, log {log}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    if not (args.build / "kernel.kern").is_file() or not (args.build / "test-initramfs.cpio").is_file():
        raise RuntimeError("build must contain kernel.kern and test-initramfs.cpio")
    shutil.rmtree(args.work, ignore_errors=True)
    args.work.mkdir(parents=True)
    image = args.work / "fixture.img"
    build_image(image)
    scratch = SIZE // BLOCK - 1
    skip = scratch - 1
    initramfs = fixture_initramfs(args.build, args.work, scratch, skip)
    boot(args.build, args.work, image, initramfs)


if __name__ == "__main__":
    main()
