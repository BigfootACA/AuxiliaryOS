#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create and address the partitioned FAT16 Windows proof disk."""

import argparse
from pathlib import Path
import secrets
import struct
import subprocess


SECTOR_SIZE = 512
PARTITION_LBA = 2048
PARTITION_OFFSET = PARTITION_LBA * SECTOR_SIZE
DISK_SIZE = 64 * 1024 * 1024
PARTITION_SECTORS = (DISK_SIZE - PARTITION_OFFSET) // SECTOR_SIZE


def validate_probe(path):
    """Check the helper is a PE32+ ARM64 image before it enters the guest."""
    path = Path(path).resolve(strict=True)
    data = path.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise RuntimeError("ACPI probe is not a PE image")
    offset = struct.unpack_from("<I", data, 0x3c)[0]
    if offset < 0x40 or offset + 24 > len(data) or data[offset : offset + 4] != b"PE\0\0":
        raise RuntimeError("ACPI probe has no PE signature")
    if struct.unpack_from("<H", data, offset + 4)[0] != 0xaa64:
        raise RuntimeError("ACPI probe is not an ARM64 image")
    if struct.unpack_from("<H", data, offset + 24)[0] != 0x20b:
        raise RuntimeError("ACPI probe is not PE32+")
    return path


def image_spec(image):
    image = Path(image).resolve()
    with image.open("rb") as stream:
        mbr = stream.read(SECTOR_SIZE)
        if len(mbr) != SECTOR_SIZE or mbr[510:] != b"\x55\xaa":
            raise RuntimeError("proof disk has no valid MBR signature")
        status, _, kind, _, start, sectors = struct.unpack("<B3sB3sII", mbr[446:462])
        if (status != 0 or kind != 0x0e or start != PARTITION_LBA or
                sectors != PARTITION_SECTORS or any(mbr[462:510]) or
                image.stat().st_size != DISK_SIZE):
            raise RuntimeError("proof disk must contain its single aligned FAT16 partition")
        stream.seek(PARTITION_OFFSET)
        boot = stream.read(SECTOR_SIZE)
    if (len(boot) != SECTOR_SIZE or boot[510:] != b"\x55\xaa" or
            struct.unpack_from("<H", boot, 11)[0] != SECTOR_SIZE or
            struct.unpack_from("<I", boot, 28)[0] != PARTITION_LBA or
            boot[54:62] != b"FAT16   "):
        raise RuntimeError("proof partition has an invalid FAT16 boot sector")
    return f"{image}@@{PARTITION_OFFSET}"


def create(image, batch, case_id, acpi_probe=None, mkfs="mkfs.fat", mcopy="mcopy"):
    image = Path(image)
    batch = Path(batch).resolve(strict=True)
    case_id = Path(case_id).resolve(strict=True)
    mbr = bytearray(SECTOR_SIZE)
    struct.pack_into("<I", mbr, 440, secrets.randbelow(0xffffffff) + 1)
    struct.pack_into("<B3sB3sII", mbr, 446, 0, b"\xfe\xff\xff", 0x0e,
                     b"\xfe\xff\xff", PARTITION_LBA, PARTITION_SECTORS)
    mbr[510:] = b"\x55\xaa"
    with image.open("xb") as stream:
        stream.write(mbr)
        stream.truncate(DISK_SIZE)
    subprocess.run(
        [mkfs, "-F", "16", "-n", "EFIPROOF", "-h", str(PARTITION_LBA),
         f"--offset={PARTITION_LBA}", str(image), str(PARTITION_SECTORS // 2)],
        check=True,
    )
    spec = image_spec(image)
    sources = [(batch, "::EFITEST.CMD"), (case_id, "::EFITEST.ID")]
    if acpi_probe is not None:
        sources.append((validate_probe(acpi_probe), "::ACPIWIN.EXE"))
    for source, destination in sources:
        subprocess.run([mcopy, "-i", spec, str(source), destination], check=True)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--batch", required=True, type=Path)
    parser.add_argument("--case-id", required=True, type=Path)
    parser.add_argument("--acpi-probe", type=Path, help="ARM64 PE helper copied as ACPIWIN.EXE")
    parser.add_argument("--validate-probe", type=Path, help="Validate an ARM64 PE helper and exit")
    args = parser.parse_args()
    if args.validate_probe:
        validate_probe(args.validate_probe)
        print("PASS: ARM64 ACPI probe PE")
        return
    create(args.image, args.batch, args.case_id, args.acpi_probe)
    print(f"PROOF PARTITION: {image_spec(args.image)}")


if __name__ == "__main__":
    try:
        run()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"FAIL: {error}")
