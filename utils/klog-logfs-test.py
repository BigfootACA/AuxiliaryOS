#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create and inspect the GPT/vfat disk used by the kernel logfs test."""

from pathlib import Path
import argparse
import hashlib
import re
import shutil
import subprocess
import tempfile
import time


SECTOR = 512
START = 2048
SECTORS = 122880
KLOG_NAME = re.compile(r"^klog-\d{10}\.log$")
SEED_SEQUENCE = 42
FIRMWARE_FILES = {
    "UefiLog1.txt": b"UEFI firmware log fixture\n",
    "klog-00042.log": b"Non-owned filename fixture\n",
    "KLOG-~1.LOG": b"Firmware-owned short-name alias fixture\n",
}


def run(command, **kwargs):
    environment = dict(kwargs.pop("env", {}))
    environment.setdefault("LC_ALL", "C.UTF-8")
    subprocess.run(command, check=True, env=environment, **kwargs)


def require_tools():
    for tool in ("dd", "fsck.fat", "mdir", "mcopy", "mkfs.fat", "sfdisk", "truncate"):
        if not shutil.which(tool):
            raise SystemExit(f"missing required tool: {tool}")


def partition_path(disk, index=1):
    suffix = ".partition.img" if index == 1 else f".partition{index}.img"
    return disk.with_suffix(suffix)


def make_partition_image(disk, index=1, directory_file=False, full=False, foreign_fill=False):
    partition = partition_path(disk, index)
    small = full or foreign_fill
    with partition.open("wb") as stream:
        stream.truncate(4 * 1024 * 1024 if small else SECTORS * SECTOR)
    run(["mkfs.fat", "-F", "16" if small else "32", "-S", "512", "-s", "1", "-n", "LOGFS", str(partition)],
        stdout=subprocess.DEVNULL)
    with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
        for name, data in FIRMWARE_FILES.items():
            firmware = Path(temp) / name
            firmware.write_bytes(data)
            run(["mcopy", "-i", str(partition), str(firmware), f"::/{name}"])
        if full:
            filler = Path(temp) / "UefiFull.bin"
            with filler.open("wb") as stream:
                stream.truncate(full_bytes(partition))
            run(["mcopy", "-i", str(partition), str(filler), "::/UefiFull.bin"])
        if foreign_fill:
            filler = Path(temp) / "ForeignFill.bin"
            with filler.open("wb") as stream:
                stream.truncate(max(0, full_bytes(partition) - 32768))
            run(["mcopy", "-i", str(partition), str(filler), "::/ForeignFill.bin"])
    if directory_file:
        foreign = disk.with_suffix(".AUXOS.txt")
        foreign.write_text("firmware-owned AUXOS file fixture\n", encoding="utf-8")
        run(["mcopy", "-i", str(partition), str(foreign), "::/AUXOS"])
        foreign.unlink()
    return partition


def create(disk, directory=False, duplicate=False, directory_file=False, quota_seed=False,
           full=False, foreign_fill=False):
    require_tools()
    disk = disk.resolve()
    disk.parent.mkdir(parents=True, exist_ok=True)
    partitions = 2 if duplicate else 1
    disk_bytes = (START + partitions * SECTORS + 2048) * SECTOR
    with disk.open("wb") as stream:
        stream.truncate(disk_bytes)
    partition_rows = [f"{START + index * SECTORS},{SECTORS}" for index in range(partitions)]
    sfdisk = "\n".join(["label: gpt", "unit: sectors", *partition_rows, ""])
    run(["sfdisk", "--quiet", str(disk)], input=sfdisk, text=True)
    for index in range(1, partitions + 1):
        run(["sfdisk", "--part-label", str(disk), str(index), "logfs"])
        partition = make_partition_image(
            disk, index, directory_file and index == 1, full,
            foreign_fill and index == 1,
        )
        if not directory and not duplicate and not full and index == 1:
            seed = disk.with_suffix(".seed.log")
            seed.write_text(
                "# kernel=fixture git_tip=fixture boot_time=0.000000000 cmdline=fixture\n"
                "Kernel version fixture\n",
                encoding="utf-8",
            )
            if quota_seed:
                with seed.open("ab") as stream:
                    stream.write(b"Old log filler\n" * 4090)
            run(["mcopy", "-i", str(partition), str(seed),
                 f"::/klog-{SEED_SEQUENCE:010d}.log"])
            seed.unlink()
        with disk.open("r+b") as stream:
            stream.seek((START + (index - 1) * SECTORS) * SECTOR)
            stream.write(partition.read_bytes())
        partition.unlink()
    case = "duplicate" if duplicate else "dir-file" if directory_file else \
        "foreign-fill" if foreign_fill else "dir-missing" if directory else "root"
    print(f"created {disk} ({case})")


def extract_partition(disk, index=1):
    partition = partition_path(disk, index)
    with partition.open("wb") as stream:
        stream.truncate(SECTORS * SECTOR)
    with disk.open("rb") as source, partition.open("r+b") as target:
        source.seek((START + (index - 1) * SECTORS) * SECTOR)
        target.write(source.read(SECTORS * SECTOR))
    return partition


def list_names(partition, path="::"):
    result = subprocess.run(
        ["mdir", "-b", "-i", str(partition), path],
        check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    names = []
    for line in result.stdout.splitlines():
        line = line.strip().rstrip("/")
        if line:
            names.append(line.rsplit("/", 1)[-1])
    return names


def read_file(partition, name, output, path="::"):
    prefix = path.rstrip(":/")
    source = f"::/{name}" if not prefix else f"{prefix}/{name}"
    run(["mcopy", "-i", str(partition), source, str(output)])
    return output.read_bytes()


def full_bytes(partition):
    with partition.open("rb") as stream:
        bpb = stream.read(SECTOR)
    reserved = int.from_bytes(bpb[14:16], "little")
    root_sectors = (int.from_bytes(bpb[17:19], "little") * 32 + SECTOR - 1) // SECTOR
    total = int.from_bytes(bpb[19:21], "little") or int.from_bytes(bpb[32:36], "little")
    fat_sectors = int.from_bytes(bpb[22:24], "little") or int.from_bytes(bpb[36:40], "little")
    assert total and fat_sectors and bpb[13] == 1
    return (total - reserved - bpb[16] * fat_sectors - root_sectors - len(FIRMWARE_FILES)) * SECTOR


def verify_full(disk):
    partition = extract_partition(disk)
    try:
        run(["fsck.fat", "-n", str(partition)])
        with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
            expected = {**FIRMWARE_FILES, "UefiFull.bin": bytes(full_bytes(partition))}
            for name, contents in expected.items():
                data = read_file(partition, name, Path(temp) / name)
                if hashlib.sha256(data).digest() != hashlib.sha256(contents).digest():
                    raise AssertionError(f"{name} changed on the full volume")
            print("full volume: firmware hashes unchanged")
    finally:
        partition.unlink(missing_ok=True)


def verify_small_quota(disk):
    """A quota below the header must reject the new boot without rotation."""
    require_tools()
    disk = disk.resolve()
    partition = extract_partition(disk)
    try:
        fsck = subprocess.run(
            ["fsck.fat", "-n", str(partition)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if fsck.returncode:
            raise AssertionError(f"fsck.fat failed:\n{fsck.stdout}")
        names = list_names(partition)
        owned = sorted(name for name in names if KLOG_NAME.fullmatch(name))
        expected_name = f"klog-{SEED_SEQUENCE:010d}.log"
        if owned != [expected_name]:
            raise AssertionError(f"small quota changed owned logs: {owned}")
        with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
            for name, expected in FIRMWARE_FILES.items():
                data = read_file(partition, name, Path(temp) / name)
                if hashlib.sha256(data).digest() != hashlib.sha256(expected).digest():
                    raise AssertionError(f"{name} changed under small quota")
            seed = read_file(partition, expected_name, Path(temp) / expected_name)
            expected_seed = (
                b"# kernel=fixture git_tip=fixture boot_time=0.000000000 cmdline=fixture\n"
                b"Kernel version fixture\n"
            )
            if hashlib.sha256(seed).digest() != hashlib.sha256(expected_seed).digest():
                raise AssertionError("the pre-existing log was deleted or changed")
        print(f"verified {disk}: sub-header quota preserved the seed log and firmware files")
    finally:
        partition.unlink(missing_ok=True)


def verify(disk, minimum=1, keep=None, minimum_sequence=0, contiguous=False, quota=None,
           stress_drops=None, check_clock=False):
    require_tools()
    disk = disk.resolve()
    partition = extract_partition(disk)
    try:
        fsck = subprocess.run(
            ["fsck.fat", "-n", str(partition)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if fsck.returncode:
            raise AssertionError(f"fsck.fat failed:\n{fsck.stdout}")
        names = list_names(partition)
        log_path = "::"
        if not any(KLOG_NAME.fullmatch(name) for name in names):
            log_path = "::/AUXOS/KLOG"
            try:
                names = list_names(partition, log_path)
            except subprocess.CalledProcessError:
                names = []
        logs = sorted(name for name in names if KLOG_NAME.fullmatch(name))
        if len(logs) < minimum:
            raise AssertionError(f"only {len(logs)} strict klog files: {logs}")
        if logs and int(logs[0][5:15]) < minimum_sequence:
            raise AssertionError(f"boot sequence reset below {minimum_sequence}: {logs}")
        if any(name != f"klog-{int(name[5:15]):010d}.log" for name in logs):
            raise AssertionError(f"non-canonical klog filename: {logs}")
        total_log_bytes = 0
        with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
            for name, expected in FIRMWARE_FILES.items():
                data = read_file(partition, name, Path(temp) / name)
                if hashlib.sha256(data).digest() != hashlib.sha256(expected).digest():
                    raise AssertionError(f"{name} changed")
                print(f"{name} unchanged: {hashlib.sha256(data).hexdigest()}")
        previous_sequence = -1
        for name in logs:
            sequence = int(name[5:15])
            if sequence <= previous_sequence:
                raise AssertionError("klog sequence order is not increasing")
            if contiguous and previous_sequence >= 0 and sequence != previous_sequence + 1:
                raise AssertionError("klog boot sequence did not increment from the prior file")
            previous_sequence = sequence
            output = disk.with_suffix(f".{sequence}.log")
            data = read_file(partition, name, output, log_path)
            total_log_bytes += len(data)
            content = data.decode("utf-8", "replace")
            if not content.startswith("# kernel="):
                raise AssertionError(f"{name} has no kernel header")
            header = content.splitlines()[0]
            if "git_tip=" not in header or "cmdline=" not in header:
                raise AssertionError(f"{name} header lacks build/cmdline identity")
            if check_clock and sequence != SEED_SEQUENCE:
                boot = re.search(r" boot_time=([0-9]+)\.[0-9]{9} cmdline=", header)
                now = int(time.time())
                if not boot or not now - 3600 <= int(boot[1]) <= now + 60:
                    raise AssertionError(f"{name} boot timestamp does not match the QEMU RTC: {header}")
                print(f"{name}: {header}")
            payload = content.splitlines()[1:]
            if not payload:
                raise AssertionError(f"{name} has no persisted kernel records")
            if stress_drops is not None and name == logs[-1]:
                if payload[-1] != f"# dropped_records={stress_drops}":
                    raise AssertionError(f"{name} did not record the measured drop total {stress_drops}")
            elif sequence != SEED_SEQUENCE:
                booted = [line for line in payload if "kernel boot completed" in line]
                shutdown = [line for line in payload if "kernel-only tests finished, powering off" in line]
                if not booted or not shutdown or payload.index(booted[0]) >= payload.index(shutdown[0]):
                    raise AssertionError(f"{name} lost or reordered boot/shutdown records")
            last_time = -1.0
            for line in payload:
                match = re.match(r"^\[\s*([0-9]+\.[0-9]+)\]", line)
                if not match:
                    continue
                current_time = float(match.group(1))
                if current_time < last_time:
                    raise AssertionError(f"{name} record timestamps are out of order")
                last_time = current_time
        if keep is not None and len(logs) > keep:
            raise AssertionError(f"rotation retained {len(logs)} files, expected <= {keep}")
        if quota is not None and total_log_bytes > quota:
            raise AssertionError(f"retained logs use {total_log_bytes} bytes, above quota {quota}")
        print(f"verified {disk}: fsck clean, logs={logs}, total bytes={total_log_bytes}, firmware hash unchanged")
    finally:
        partition.unlink(missing_ok=True)
        for path in disk.parent.glob(f"{disk.stem}.*.log"):
            path.unlink(missing_ok=True)


def verify_foreign(disk):
    require_tools()
    disk = disk.resolve()
    partition = extract_partition(disk)
    try:
        run(["fsck.fat", "-n", str(partition)])
        with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
            for name, contents in FIRMWARE_FILES.items():
                data = read_file(partition, name, Path(temp) / name)
                if hashlib.sha256(data).digest() != hashlib.sha256(contents).digest():
                    raise AssertionError(f"{name} changed on the foreign-filled volume")
            fill = read_file(partition, "ForeignFill.bin", Path(temp) / "ForeignFill.bin")
            if hashlib.sha256(fill).digest() != hashlib.sha256(b"\0" * len(fill)).digest():
                raise AssertionError("ForeignFill.bin changed")
        print("foreign files unchanged: fsck clean")
    finally:
        partition.unlink(missing_ok=True)


def verify_nondir(disk):
    require_tools()
    disk = disk.resolve()
    partition = extract_partition(disk)
    try:
        fsck = subprocess.run(
            ["fsck.fat", "-n", str(partition)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
        if fsck.returncode:
            raise AssertionError(f"fsck.fat failed:\n{fsck.stdout}")
        names = list_names(partition)
        if any(KLOG_NAME.fullmatch(name) and name != f"klog-{SEED_SEQUENCE:010d}.log"
               for name in names):
            raise AssertionError(f"persistence wrote into invalid directory path: {names}")
        with tempfile.TemporaryDirectory(dir=disk.parent) as temp:
            firmware = Path(temp) / "UefiLog1.txt"
            auxos = Path(temp) / "AUXOS"
            seed = Path(temp) / "seed.log"
            firmware.write_bytes(read_file(partition, "UefiLog1.txt", firmware))
            auxos.write_bytes(read_file(partition, "AUXOS", auxos))
            seed.write_bytes(read_file(partition, f"klog-{SEED_SEQUENCE:010d}.log", seed))
            if hashlib.sha256(firmware.read_bytes()).digest() != hashlib.sha256(
                b"UEFI firmware log fixture\n"
            ).digest():
                raise AssertionError("UefiLog1.txt changed")
            if hashlib.sha256(auxos.read_bytes()).digest() != hashlib.sha256(
                b"firmware-owned AUXOS file fixture\n"
            ).digest():
                raise AssertionError("existing AUXOS file changed")
            expected_seed = (
                b"# kernel=fixture git_tip=fixture boot_time=0.000000000 cmdline=fixture\n"
                b"Kernel version fixture\n"
            )
            if hashlib.sha256(seed.read_bytes()).digest() != hashlib.sha256(expected_seed).digest():
                raise AssertionError("preexisting klog-named file changed")
        print(f"verified {disk}: invalid path preserved files and FAT is clean")
    finally:
        partition.unlink(missing_ok=True)


def corrupt(disk):
    require_tools()
    disk = disk.resolve()
    partition = extract_partition(disk)
    try:
        with partition.open("r+b") as stream:
            bpb = stream.read(SECTOR)
            reserved = int.from_bytes(bpb[14:16], "little")
            fat_sectors = int.from_bytes(bpb[36:40], "little")
            assert bpb[16] == 2 and fat_sectors
            # Leave the primary clean bit alone and damage the backup FAT.
            stream.seek((reserved + fat_sectors) * SECTOR)
            stream.write(bytes(SECTOR))
        with disk.open("r+b") as stream:
            stream.seek(START * SECTOR)
            stream.write(partition.read_bytes())
    finally:
        partition.unlink(missing_ok=True)
    print(f"corrupted FAT metadata in {disk}")


def main():
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest="command", required=True)
    create_parser = subparsers.add_parser("create")
    create_parser.add_argument("disk", type=Path)
    create_parser.add_argument("--directory", action="store_true")
    create_parser.add_argument("--duplicate", action="store_true")
    create_parser.add_argument("--directory-file", action="store_true")
    create_parser.add_argument("--quota-seed", action="store_true")
    create_parser.add_argument("--full", action="store_true")
    create_parser.add_argument("--foreign-fill", action="store_true")
    verify_parser = subparsers.add_parser("verify")
    verify_parser.add_argument("disk", type=Path)
    verify_parser.add_argument("--minimum", type=int, default=1)
    verify_parser.add_argument("--keep", type=int)
    verify_parser.add_argument("--minimum-sequence", type=int, default=0)
    verify_parser.add_argument("--contiguous", action="store_true")
    verify_parser.add_argument("--quota", type=int)
    verify_parser.add_argument("--stress-drops", type=int)
    verify_parser.add_argument("--check-clock", action="store_true")
    subparsers.add_parser("verify-nondir").add_argument("disk", type=Path)
    subparsers.add_parser("verify-full").add_argument("disk", type=Path)
    subparsers.add_parser("verify-small-quota").add_argument("disk", type=Path)
    subparsers.add_parser("verify-foreign").add_argument("disk", type=Path)
    subparsers.add_parser("corrupt").add_argument("disk", type=Path)
    args = parser.parse_args()
    if args.command == "create":
        create(
            args.disk,args.directory,args.duplicate,args.directory_file,
            args.quota_seed,args.full,args.foreign_fill,
        )
    elif args.command == "verify":
        verify(
            args.disk,
            args.minimum,
            args.keep,
            args.minimum_sequence,
            args.contiguous,
            args.quota,
            args.stress_drops,
            args.check_clock,
        )
    elif args.command == "verify-nondir":
        verify_nondir(args.disk)
    elif args.command == "verify-full":
        verify_full(args.disk)
    elif args.command == "verify-small-quota":
        verify_small_quota(args.disk)
    elif args.command == "verify-foreign":
        verify_foreign(args.disk)
    else:
        corrupt(args.disk)


if __name__ == "__main__":
    main()
