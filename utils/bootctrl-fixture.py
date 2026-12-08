#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Make two GPT disks and check their complete final byte images."""
import struct
import sys
from pathlib import Path
from zlib import crc32

SUCCESS = 1 << 54
UNBOOTABLE = 1 << 55
ATTRS = (0x102f000000000001 | UNBOOTABLE, 0x404a000000000004)
TYPE = bytes(range(1, 17))


def image(slot, sector, attrs, auto):
    blocks = 1024
    disk = bytearray(blocks * sector)
    disk[450] = 0xee
    struct.pack_into("<II", disk, 454, 1, blocks - 1)
    disk[510:512] = b"\x55\xaa"
    entries = bytearray(128 * 128)
    for index, (name, flags) in enumerate((
        ("boot_" + slot, attrs),
        ("vbmeta_" + slot, 1 << 50 if slot == "a" else 0),
        ("bootctrl-test" if auto and slot == "a" else "other", 1 << 60),
    )):
        offset = index * 128
        struct.pack_into("<16s16sQQQ", entries, offset, TYPE,
                         bytes([index + 1 + 4 * (slot == "b")]) * 16,
                         64 + index, 64 + index, flags)
        label = name.encode("utf-16le")
        entries[offset + 56:offset + 56 + len(label)] = label
    for lba, peer, array, tail in ((1, blocks - 1, 2, 0x43),
                                   (blocks - 1, 1, blocks - 1 - len(entries) // sector, 0x87)):
        disk[array * sector:array * sector + len(entries)] = entries
        header = bytearray(sector)
        struct.pack_into("<8sIIIIQQQQ16sQIII", header, 0, b"EFI PART",
                         0x10000, 92, 0, 0, lba, peer, 40, blocks - 40,
                         bytes([ord(slot)]) * 16, array, 128, 128, crc32(entries))
        struct.pack_into("<I", header, 16, crc32(header[:92]))
        header[-1] = tail
        disk[lba * sector:(lba + 1) * sector] = header
    disk[64 * sector:64 * sector + 4] = b"BOOT"
    return disk


def image_pair(sector, attrs_a, attrs_b):
    blocks = 1024
    disk = bytearray(blocks * sector)
    disk[450] = 0xee
    struct.pack_into("<II", disk, 454, 1, blocks - 1)
    disk[510:512] = b"\x55\xaa"
    entries = bytearray(128 * 128)
    for index, (name, flags) in enumerate((
        ("boot_a", attrs_a),
        ("boot_b", attrs_b),
        ("init_boot_a", 0),
        ("vendor_boot_a", 0),
        ("dtbo_a", 0),
        ("vbmeta_a", 1 << 50),
        ("vbmeta_b", 0),
    )):
        offset = index * 128
        struct.pack_into("<16s16sQQQ", entries, offset, TYPE,
                         bytes([index + 1]) * 16,
                         64 + index, 64 + index, flags)
        label = name.encode("utf-16le")
        entries[offset + 56:offset + 56 + len(label)] = label
    for lba, peer, array, tail in ((1, blocks - 1, 2, 0x43),
                                   (blocks - 1, 1,
                                    blocks - 1 - len(entries) // sector,
                                    0x87)):
        disk[array * sector:array * sector + len(entries)] = entries
        header = bytearray(sector)
        struct.pack_into("<8sIIIIQQQQ16sQIII", header, 0, b"EFI PART",
                         0x10000, 92, 0, 0, lba, peer, 40, blocks - 40,
                         b"a" * 16, array, 128, 128, crc32(entries))
        struct.pack_into("<I", header, 16, crc32(header[:92]))
        header[-1] = tail
        disk[lba * sector:(lba + 1) * sector] = header
    disk[64 * sector:64 * sector + 4] = b"BOOT"
    return disk


def corrupt_entry(disk, sector):
    disk=bytearray(disk)
    blocks=len(disk)//sector
    for lba in (1,blocks-1):
        header=bytearray(disk[lba*sector:(lba+1)*sector])
        array_lba,count,stride=struct.unpack_from("<QII",header,72)
        entry=array_lba*sector+2*stride
        struct.pack_into("<QQ",disk,entry+32,1,2)
        entries=disk[array_lba*sector:array_lba*sector+count*stride]
        struct.pack_into("<I",header,88,crc32(entries))
        struct.pack_into("<I",header,16,0)
        struct.pack_into("<I",header,16,crc32(header[:struct.unpack_from("<I",header,12)[0]]))
        disk[lba*sector:(lba+1)*sector]=header
    return disk


def corrupt_lun(disk):
    disk=bytearray(disk)
    disk[512+16]^=1
    return disk


def main(action, prefix, mode):
    auto = mode in ("auto","single","bad-lun","bad-entry","io-error",
                    "stale-slot")
    if mode == "stale-slot":
        expected = image_pair(512, 0x000a000000000004,
                              0x102f000000000001)
        path = Path(f"{prefix}-a.img")
        if action == "make":
            path.write_bytes(expected)
        elif path.read_bytes() != expected:
            raise SystemExit(f"{path}: GPT or unrelated bytes differ from expected")
        if action == "check":
            print("GPT copies, CRCs and untouched bytes match on all fixture disks")
        return
    if mode == "auto":
        attrs_a = ATTRS[0] & ~UNBOOTABLE
        attrs_b = ATTRS[1]
        if action == "check":
            attrs_a = 0x1017000000000001
        expected = image_pair(512, attrs_a, attrs_b)
        path = Path(f"{prefix}-a.img")
        if action == "make":
            path.write_bytes(expected)
        elif path.read_bytes() != expected:
            raise SystemExit(f"{path}: GPT or unrelated bytes differ from expected")
        if action == "check":
            print("GPT copies, CRCs and untouched bytes match on all fixture disks")
        return
    slots = "a" if mode == "single" else "ab"
    for index, slot in enumerate(slots):
        path = Path(f"{prefix}-{slot}.img")
        attrs = ATTRS[index]
        if auto and slot == "a":
            attrs &= ~UNBOOTABLE
            if action == "check" and mode == "auto":
                attrs = 0x1027000000000001
        if action == "check":
            if not index and not auto:
                attrs = 0x106f000000000001
            elif not auto:
                attrs = 0x404a000000000004
        expected = image(slot, 512 if not index else 4096, attrs, auto)
        if action == "make":
            path.write_bytes(expected)
        elif path.read_bytes() != expected:
            raise SystemExit(f"{path}: GPT or unrelated bytes differ from expected")
    if mode in ("bad-lun","bad-entry","io-error"):
        bad=Path(f"{prefix}-bad.img")
        expected=image("x",512,0,True)
        if mode == "bad-lun":
            expected=corrupt_lun(expected)
        elif mode == "bad-entry":
            expected=corrupt_entry(expected,512)
        if action == "make":
            bad.write_bytes(expected)
            if mode == "io-error":
                # Fail reads of the primary GPT header, leaving the raw image intact.
                Path(f"{prefix}.blkdebug").write_text(
                    '[inject-error]\nevent = "read_aio"\nerrno = "5"\n'
                    'sector = "1"\nimmediately = "on"\n')
        elif bad.read_bytes() != expected:
            raise SystemExit(f"{bad}: fault fixture was modified")
    if action == "check":
        print("GPT copies, CRCs and untouched bytes match on all fixture disks")


if __name__ == "__main__":
    main(*sys.argv[1:])
