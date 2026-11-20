#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

"""Exercise the kernel resize path on a disposable QEMU disk."""

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import socket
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
            return logical + length - BLOCK_SIZE, physical + length - BLOCK_SIZE
    raise RuntimeError("fixture payload has no mapped block past the shrink boundary")


def make_image(work, encrypted=False, default_key=False):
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
        retained, physical = tail_extent(payload)
        if retained > 0:
            root("fallocate", "--punch-hole", "--offset", "0", "--length", str(retained), payload)
        end = retained + BLOCK_SIZE
        if end < payload.stat().st_size:
            root("truncate", "--size", str(end), payload)
        root("sync", "-f", mountpoint)
        if tail_extent(payload) != (retained, physical):
            raise RuntimeError("tail block moved while preparing the fixture")
        expected_hash = digest(payload)
    finally:
        root("umount", mountpoint)
    disk = work / "disk.img"
    disk.touch()
    sectors = GROWN_BLOCKS * (BLOCK_SIZE // 512)
    os.truncate(disk, (PARTITION_START + sectors + 2048) * 512)
    initial_sectors = (OLD_BLOCKS * BLOCK_SIZE // 512) if default_key else sectors
    run("sfdisk", "--quiet", disk,
        input=f"label: gpt\nstart={PARTITION_START}, size={initial_sectors}, name=aux-f2fs-resize-fixture\n",
        text=True)
    ciphertext = None
    if default_key:
        with image.open("r+b") as contents:
            contents.seek(physical)
            ciphertext = contents.read(BLOCK_SIZE)
            metadata_crypt(contents, 0, OLD_BLOCKS, ciphertext)
    run("dd", f"if={image}", f"of={disk}", "bs=1M", "seek=1", "conv=notrunc,sparse", "status=none")
    return disk, expected_hash, ciphertext


def metadata_crypt(contents, offset, blocks, ciphertext, decrypt=False):
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

    # Match the synthetic target's 16-sector IV offset and DUN base of 7.
    # FBE ciphertext must stay byte-identical when its physical block moves.
    key = bytes(range(2, 66))
    positions = []
    for block in range(blocks):
        position = offset + block * BLOCK_SIZE
        contents.seek(position)
        data = contents.read(BLOCK_SIZE)
        if len(data) != BLOCK_SIZE:
            raise RuntimeError("short metadata fixture block")
        if data == ciphertext:
            positions.append(block)
            continue
        cipher = Cipher(algorithms.AES(key), modes.XTS((block + 9).to_bytes(16, "little")))
        transform = cipher.decryptor() if decrypt else cipher.encryptor()
        contents.seek(position)
        contents.write(transform.update(data) + transform.finalize())
    if len(positions) != 1:
        raise RuntimeError(f"expected one FBE data block, found {positions}")
    return positions[0]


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


def check_image(work, disk, blocks, expected_hash, log, encrypted, ciphertext=None):
    image = work / "result.img"
    run("dd", f"if={disk}", f"of={image}", "bs=1M", "skip=1",
        f"count={blocks * BLOCK_SIZE // (1 << 20)}", "conv=sparse", "status=none")
    if ciphertext is not None:
        with image.open("r+b") as contents:
            position = metadata_crypt(contents, 0, blocks, ciphertext, decrypt=True)
        print(f"default-key readback: FBE payload at block {position}", flush=True)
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


def coordinator_boot(args, work, disk, journal, target, cut, log):
    # Recover the separate system journal filesystem before starting the
    # coordinator again. The userdata image is only ever checked read-only.
    with log.with_suffix(".journal-fsck.log").open("wb") as report:
        status = subprocess.run(("e2fsck", "-p", journal), stdout=report,
                                stderr=subprocess.STDOUT).returncode
    if status not in (0, 1):
        raise RuntimeError(f"journal filesystem check failed with status {status}")
    entry = work / "usr/bin/userdata-resize-test"
    if not entry.exists():
        entry.parent.mkdir(parents=True)
        entry.write_bytes(args.coordinator.read_bytes())
        entry.chmod(0o755)
    (work / "resize-args").write_text(f"{target} {cut}\n")
    initrd = work / "coordinator.cpio"
    with initrd.open("wb") as output:
        with args.initramfs.open("rb") as source:
            while chunk := source.read(1 << 20):
                output.write(chunk)
        output.flush()
        run("cpio", "--create", "--quiet", "--format=newc", cwd=work, stdout=output,
            input=b"usr\nusr/bin\nusr/bin/userdata-resize-test\nresize-args\n")

    # Use a relative QMP path in the scratch directory to fit sockaddr_un.
    qmp_path = work / "qmp.sock"
    qmp_path.unlink(missing_ok=True)
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    command = ("aux-slot", "timeout", "240", args.qemu, "-machine", "virt", "-accel", accel,
               "-cpu", "host" if accel == "kvm" else "cortex-a72", "-smp", "2", "-m", "768",
               "-nographic", "-no-reboot", "-kernel", args.kernel.resolve(), "-initrd", initrd,
               "-qmp", "unix:qmp.sock,server=on,wait=off", "-drive",
               f"file={journal},if=none,format=raw,cache=directsync,id=journal",
               "-device", "virtio-blk-pci,drive=journal,addr=0x2", "-drive",
               f"file={disk},if=none,format=raw,cache=directsync,id=data",
               "-device", "virtio-blk-pci,drive=data,addr=0x3", "-append",
               "loglevel=6 usb_gadget_functions=adb driver_selftest=userdata-resize-fixture "
               "rdinit=/usr/bin/userdata-resize-test poweroff_after_test")
    marker = f"userdata-resize-cut {cut}" if cut >= 0 else f"Verified userdata size: {target} blocks"
    found = False
    with log.open("w", buffering=1) as output, subprocess.Popen(command, cwd=work, stdout=subprocess.PIPE,
                                                    stderr=subprocess.STDOUT, text=True,
                                                    errors="replace") as guest:
        for line in guest.stdout:
            output.write(line)
            if marker not in line:
                continue
            found = True
            if cut >= 0:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as qmp:
                    qmp.settimeout(5)
                    qmp.connect(str(qmp_path))
                    with qmp.makefile("rb") as replies:
                        if "QMP" not in json.loads(replies.readline()):
                            raise RuntimeError("QEMU did not send a QMP greeting")
                        qmp.sendall(b'{"execute":"qmp_capabilities"}\r\n')
                        if "return" not in json.loads(replies.readline()):
                            raise RuntimeError("QEMU did not negotiate QMP capabilities")
                        qmp.sendall(b'{"execute":"quit"}\r\n')
                        while reply := replies.readline():
                            message = json.loads(reply)
                            if "error" in message:
                                raise RuntimeError(f"QEMU rejected quit: {message['error']}")
                            if "return" in message:
                                break
        if guest.wait() or not found:
            raise RuntimeError(f"coordinator boot did not reach {marker!r}, see {log}")


def coordinator_test(args, work):
    disk, expected_hash, ciphertext = make_image(work, encrypted=True, default_key=True)
    journal = work / "journal.img"
    journal.touch()
    os.truncate(journal, 32 * 1024 * 1024)
    journal_features = "^has_journal,^orphan_file,^metadata_csum_seed,^metadata_csum,^dir_nlink"
    run("mkfs.ext4", "-q", "-F", "-O", journal_features, journal)
    for target, phase in ((GROWN_BLOCKS, "grow"), (SHRUNK_BLOCKS, "shrink")):
        if args.cut and args.cut[0] == phase:
            cut = int(args.cut[1])
            log = f"{phase}-cut-{cut}"
            coordinator_boot(args, work, disk, journal, target, cut, args.logs / f"{log}.log")
            if phase == "grow":
                gpt_blocks = OLD_BLOCKS if cut in (0, 1) else target
                fs_blocks = target if cut in (6, 8, 9) else OLD_BLOCKS
            else:
                gpt_blocks = target if cut in (3, 8, 9) else GROWN_BLOCKS
                fs_blocks = GROWN_BLOCKS if cut == 5 else target
            check_partition(disk, gpt_blocks)
            check_image(work, disk, fs_blocks, expected_hash, args.logs / f"{log}-fsck.log", True, ciphertext)
        coordinator_boot(args, work, disk, journal, target, -1, args.logs / f"{phase}.log")
        check_partition(disk, target)
        check_image(work, disk, target, expected_hash, args.logs / f"{phase}-fsck.log", True, ciphertext)


def check_partition(disk, blocks):
    run("sfdisk", "--verify", disk, stdout=subprocess.DEVNULL)
    table = json.loads(run("sfdisk", "--json", disk, capture_output=True).stdout)["partitiontable"]
    part, = table["partitions"]
    if part["start"] != PARTITION_START or part["size"] != blocks * BLOCK_SIZE // 512:
        raise RuntimeError(f"unexpected GPT geometry for {blocks} blocks")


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
    parser.add_argument("--coordinator", type=Path, help="guest userdata-resize-test ELF")
    parser.add_argument("--initramfs", type=Path, help="base test archive for coordinator boots")
    parser.add_argument("--cut", nargs=2, metavar=("PHASE", "ACTION"),
                        help="power off once before a coordinator action and resume on reboot")
    args = parser.parse_args()
    if args.coordinator and not args.initramfs:
        parser.error("--coordinator requires --initramfs")
    if args.cut and (not args.coordinator or args.cut[0] not in ("grow", "shrink") or
                     args.cut[1] not in tuple(str(i) for i in range(10))):
        parser.error("--cut requires --coordinator, grow or shrink, and an action from 0 to 9")
    args.logs.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="f2fs-", dir=args.scratch.resolve()) as scratch:
        work = Path(scratch)
        if args.coordinator:
            coordinator_test(args, work)
            return
        directories = ("userspace", "userspace/bin", "userspace/etc", "userspace/lib")
        for directory in directories:
            (work / directory).mkdir(parents=True)
        initrd = work / "root.cpio"
        with initrd.open("wb") as output:
            run("cpio", "--create", "--quiet", "--format=newc", cwd=work, stdout=output,
                input=("\n".join(directories) + "\n").encode())
        disk, expected_hash, _ = make_image(work, args.encrypted)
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
