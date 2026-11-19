#!/usr/bin/env python3
"""Prepare and verify MBR images for the partmgr QEMU case."""

import hashlib
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def mbr(sector, committed):
    data = bytearray(sector)
    alignment = 1024 * 1024 // sector
    for index in range(2 if committed else 1):
        struct.pack_into("<B3xB3xII", data, 446 + 16 * index,
                         0, 0x83, alignment * (index + 1), alignment)
    data[510:512] = b"\x55\xaa"
    return data


def main(action, prefix):
    for sector in (512, 4096):
        path = Path(f"{prefix}-{sector}.img")
        checksum = path.with_suffix(".sha256")
        if action == "make":
            with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
                volume = Path(tmp) / "fat.img"
                with volume.open("wb") as image:
                    image.truncate(1024 * 1024)
                subprocess.run(["mkfs.fat", "-F", "12", "-S", str(sector), volume],
                               check=True, stdout=subprocess.DEVNULL)
                contents = volume.read_bytes()
            with path.open("w+b") as image:
                image.write(mbr(sector, False))
                image.seek(1024 * 1024)
                image.write(contents)
                image.truncate(8 * 1024 * 1024)
                image.seek(sector)
                checksum.write_text(hashlib.sha256(image.read()).hexdigest())
        else:
            data = path.read_bytes()
            expected = mbr(sector, True)
            # The writer fills CHS with saturated values. LBA is authoritative.
            for offset in (447, 451, 463, 467):
                expected[offset:offset + 3] = data[offset:offset + 3]
            if (len(data) != 8 * 1024 * 1024 or data[:sector] != expected or
                    hashlib.sha256(data[sector:]).hexdigest() != checksum.read_text()):
                raise SystemExit(f"{path}: unexpected disk contents after commit")


if __name__ == "__main__":
    main(*sys.argv[1:])
