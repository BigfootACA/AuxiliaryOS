#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check keyed F2FS relocation against independent HKDF and AES-XTS."""
import argparse
import hashlib
import hmac
import mmap
import os
import re
import struct
import subprocess
import uuid
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

UUID = uuid.UUID("68925d34-7b66-47c7-8c30-d1fdef1a2152")
BLOCK = 4096
SEED = bytes((17 * i + 23) & 255 for i in range(8192))
PATCH = bytes((37 * i + 9) & 255 for i in range(257))
XATTR_MAGIC = b"\x11\x20\xf5\xf2"


def run(args, log, accepted=(0,), timeout=180):
    with log.open("wb") as output:
        result = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=output,
                                stderr=subprocess.STDOUT, timeout=timeout)
    if result.returncode not in accepted:
        raise RuntimeError(f"{args[0]} exited {result.returncode}, see {log}")
    return log.read_text(errors="replace")


def derive(context, info=b""):
    prk = hmac.digest(bytes(64), bytes(range(64)), "sha512")
    return hmac.digest(prk, b"fscrypt\0" + bytes([context]) + info + b"\1", "sha512")


def encrypt(ino, logical, data):
    key = derive(4, b"\1" + UUID.bytes)
    iv = ((ino << 32) + logical).to_bytes(16, "little")
    enc = Cipher(algorithms.AES(key), modes.XTS(iv)).encryptor()
    return enc.update(data) + enc.finalize()


def encrypt_fname_cts(key, plain):
    size = (len(plain) + 3) & ~3
    padded = plain.ljust(size, b"\0")
    cipher = Cipher(algorithms.AES(key), modes.CBC(bytes(16))).encryptor()
    if size == 16:
        return cipher.update(padded) + cipher.finalize()
    offset = (size - 1) & ~15
    prefix = cipher.update(padded[:offset]) + cipher.finalize()
    stolen = bytearray(prefix[-16:])
    for index, byte in enumerate(padded[offset:]):
        stolen[index] ^= byte
    ecb = Cipher(algorithms.AES(key), modes.ECB()).encryptor()
    return (prefix[:-16] + ecb.update(bytes(stolen)) + ecb.finalize() +
            prefix[-16:-16 + len(padded) - offset])


def symlink_nonce(raw, ino):
    for node in range(0, len(raw) - BLOCK + 1, BLOCK):
        if struct.unpack_from("<II", raw, node + 4072) != (ino, ino):
            continue
        entry = raw.find(XATTR_MAGIC, node + 3500, node + BLOCK)
        if entry < 0:
            break
        name_length, value_length = struct.unpack_from("<BH", raw, entry + 25)
        value = entry + 28 + name_length
        context = raw[value:value + value_length]
        if len(context) == 40:
            return context[24:40]
    raise ValueError("symlink encryption context not found")


def check_fs(image, log):
    report = run(["fsck.f2fs", "-f", "--dry-run", image], log)
    if "[Fail" in report or "[ASSERT" in report or "other corrupted bugs" not in report:
        raise RuntimeError(f"fsck did not confirm a clean image, see {log}")


def seed_image(work):
    tree = work / "tree"
    tree.mkdir()
    (tree / "relocate").write_bytes(SEED)
    (tree / "vault").mkdir()
    image = work / "fixture.img"
    with image.open("xb") as disk:
        disk.truncate(96 << 20)
    run(["mkfs.f2fs", "-q", "-f", "-O", "encrypt", "-U", str(UUID), image], work / "mkfs.log")
    run(["sload.f2fs", "-f", tree, image], work / "sload.log", accepted=(0, 1))
    # The single sload file has an inode, two explicit data blocks, and a
    # reserved inline xattr area. Locate it by name and verify its old bytes.
    with image.open("r+b") as disk, mmap.mmap(disk.fileno(), 0) as raw:
        nodes = [off for off in range(0, len(raw), BLOCK)
                 if raw[off + 92:off + 100] == b"relocate" and
                 struct.unpack_from("<Q", raw, off + 16)[0] == len(SEED)]
        if len(nodes) != 1:
            raise ValueError(f"expected one seed inode, found {len(nodes)}")
        node = nodes[0]
        ino, owner = struct.unpack_from("<II", raw, node + 4072)
        flags = raw[node + 3]
        if ino != owner or not flags & 1 or flags & 2:
            raise ValueError("sload did not create an inline-xattr file with block data")
        extra = struct.unpack_from("<H", raw, node + 360)[0] if flags & 32 else 0
        addresses = struct.unpack_from("<II", raw, node + 360 + extra)
        for logical, addr in enumerate(addresses):
            off = addr * BLOCK
            plain = SEED[logical * BLOCK:(logical + 1) * BLOCK]
            if raw[off:off + BLOCK] != plain:
                raise ValueError("unexpected seed file mapping")
            raw[off:off + BLOCK] = encrypt(ino, logical, plain)
        pos = node + 4052 - 50 * 4
        context = bytes([2, 1, 4, 8, 0, 0, 0, 0]) + derive(1)[:16] + bytes(range(16))
        attr = struct.pack("<II16xBBH", 0xf2f52011, 1, 9, 1, len(context)) + b"c" + context
        raw[pos:pos + 200] = attr.ljust(200, b"\0")
        raw[node + 2] |= 4
        dirs = [off for off in range(0, len(raw), BLOCK)
                if raw[off + 92:off + 97] == b"vault" and
                struct.unpack_from("<H", raw, off)[0] >> 12 == 4]
        if len(dirs) != 1 or not raw[dirs[0] + 3] & 1:
            raise ValueError("expected the vault directory with inline xattrs")
        directory = dirs[0]
        # Use a per-inode filename key so using the parent's nonce for the
        # child symlink cannot pass the host's independent CTS comparison.
        context = bytes([2, 1, 4, 0, 0, 0, 0, 0]) + derive(1)[:16] + bytes(16)
        attr = struct.pack("<II16xBBH", 0xf2f52011, 1, 9, 1, len(context)) + b"c" + context
        pos = directory + 4052 - 50 * 4
        raw[pos:pos + 200] = attr.ljust(200, b"\0")
        raw[directory + 2] |= 4
    check_fs(image, work / "seed-fsck.log")
    return image, ino


def boot(build, work, image, tests):
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    return run([os.environ.get("QEMU", "qemu-system-aarch64"),
                "-machine", "virt,virtualization=off", "-accel", accel,
                "-cpu", "host" if accel == "kvm" else "cortex-a72",
                "-smp", "2", "-m", "512", "-nographic", "-monitor", "none",
                "-no-reboot", "-nic", "none", "-kernel", build / "kernel.kern",
                "-drive", f"if=none,id=fixture,file={image},format=raw",
                "-device", "virtio-blk-pci,drive=fixture", "-append",
                f"loglevel=6 driver_selftest={tests} kernel_only_test"],
               work / "guest.log", timeout=300)


def sparse_block(logical, borders):
    """One block of the file the guest wrote around its node boundaries."""
    if 8 <= logical < 72 or any(-4 <= logical - border < 4 for border in borders):
        return bytes((logical * 31 + i * 7 + 5) & 255 for i in range(BLOCK))
    return bytes(BLOCK)


def verify_contents(build, work):
    work.mkdir()
    image, ino = seed_image(work)
    output = boot(build, work, image, "f2fs-contents")
    match = re.search(r"F2FS encrypted contents blocks=(\d+) direct=(\d+) sample=(\d+):(\d+) sha256=([0-9a-f]{64})", output)
    if not match or "F2FS encrypted contents verified" not in output:
        raise RuntimeError(f"guest failed to read across node blocks, see {work / 'guest.log'}")
    blocks, direct, logical, block = map(int, match.groups()[:4])
    borders = [direct + index * 1018 for index in range(4)]
    digest = hashlib.sha256()
    for index in range(2, blocks):
        digest.update(sparse_block(index, borders))
    if digest.hexdigest() != match[5]:
        raise RuntimeError("sparse file digest differs from host calculation")
    with image.open("rb") as disk:
        disk.seek(block * BLOCK)
        if disk.read(BLOCK) != encrypt(ino, logical, sparse_block(logical, borders)):
            raise RuntimeError("sparse file ciphertext differs from host calculation")
    check_fs(image, work / "guest-fsck.log")
    for line in re.findall(r"F2FS encrypted (?:contents took|run|border)[^\r\n]*", output):
        print(line)


def verify(build, work):
    image, ino = seed_image(work)
    output = boot(build, work, image, "f2fs-namespace,f2fs-relocation")
    if not re.search(r"F2FS namespace self test: [1-9]\d* passed, 0 failed", output):
        raise RuntimeError(f"namespace selftest failed, see {work / 'guest.log'}")
    if "F2FS encrypted file read/write verified" not in output:
        raise RuntimeError(f"guest failed to verify encrypted file I/O, see {work / 'guest.log'}")
    match = re.search(r"F2FS relocation ino=(\d+) logical=1 before=(\d+) after=(\d+) sha256=([0-9a-f]{64})", output)
    if not match or int(match[1]) != ino or match[2] == match[3]:
        raise RuntimeError(f"guest failed to verify relocation, see {work / 'guest.log'}")
    expected = bytearray(SEED)
    expected[BLOCK + 123:BLOCK + 123 + len(PATCH)] = PATCH
    if hashlib.sha256(expected).hexdigest() != match[4]:
        raise RuntimeError("remounted file digest differs from host calculation")
    with image.open("rb") as disk:
        disk.seek(int(match[3]) * BLOCK)
        if disk.read(BLOCK) != encrypt(ino, 1, bytes(expected[BLOCK:])):
            raise RuntimeError("relocated ciphertext differs from host calculation")
        link = re.search(r"F2FS encrypted symlink ino=(\d+) block=(\d+) readlink verified", output)
        if not link or not int(link[2]):
            raise RuntimeError("guest did not verify the remounted symlink")
        disk.seek(0)
        raw = disk.read()
        nonce = symlink_nonce(raw, int(link[1]))
        target = b"../documents/known-target"
        cts = encrypt_fname_cts(derive(2, nonce)[:32], target)
        disk.seek(int(link[2]) * BLOCK)
        if disk.read(2 + len(cts)) != struct.pack("<H", len(cts)) + cts:
            raise RuntimeError("symlink ciphertext differs from independent child-key CTS")
    check_fs(image, work / "guest-fsck.log")
    print(f"{match[0]}, host ciphertext verified, fsck clean")
    verify_contents(build, work / "contents")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("work", type=Path)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=False)
    verify(args.build.resolve(), args.work.resolve())
