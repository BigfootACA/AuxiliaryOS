#!/usr/bin/env python3
"""Prepare and verify GPT images for the live gpt-shrink QEMU case."""

import struct
import sys
import zlib
from pathlib import Path

SIZE = 16 * 1024 * 1024
ENTRY_COUNT = 128
ENTRY_SIZE = 128

GUID_512 = bytes.fromhex("0102030405060708090a0b0c0d0e0f10")
GUID_4096 = bytes.fromhex("1112131415161718191a1b1c1d1e1f20")
GUID_MIXED = bytes.fromhex("2122232425262728292a2b2c2d2e2f30")
GUID_MISALIGNED = bytes.fromhex("3132333435363738393a3b3c3d3e3f40")
GUID_INNER = bytes.fromhex("4142434445464748494a4b4c4d4e4f50")
GUID_MINIO = bytes.fromhex("5152535455565758595a5b5c5d5e5f60")
MISC_TYPE = bytes.fromhex("0fc63daf848347728e793d69d8477de4")
MISC_GUID = bytes.fromhex("11111111222233334444555566667777")
USERDATA_TYPE = bytes.fromhex("aaaaaaaa55554444333322221111eeee")
USERDATA_GUID = bytes.fromhex("aaaabbbbccccddddeeeeffff00001111")


def put32(data, offset, value):
    struct.pack_into("<I", data, offset, value)


def put64(data, offset, value):
    struct.pack_into("<Q", data, offset, value)


def make_header(sector, blocks, copy, entries_lba, entries, disk_guid,
                first_usable, last_usable):
    header = bytearray(sector)
    header[0:8] = b"EFI PART"
    put32(header, 8, 0x00010000)
    put32(header, 12, 92)
    put64(header, 24, blocks - 1 if copy else 1)
    put64(header, 32, 1 if copy else blocks - 1)
    put64(header, 40, first_usable)
    put64(header, 48, last_usable)
    header[56:72] = disk_guid
    put64(header, 72, entries_lba)
    put32(header, 80, ENTRY_COUNT)
    put32(header, 84, ENTRY_SIZE)
    put32(header, 88, zlib.crc32(entries))
    put32(header, 16, zlib.crc32(header[:92]))
    return header


def make_disk(sector, blocks, parts, disk_guid):
    entry_blocks = (ENTRY_COUNT * ENTRY_SIZE + sector - 1) // sector
    entries = bytearray(entry_blocks * sector)
    for index, first, last, name, type_guid, unique_guid in parts:
        offset = index * ENTRY_SIZE
        entries[offset:offset + 16] = type_guid
        entries[offset + 16:offset + 32] = unique_guid
        put64(entries, offset + 32, first)
        put64(entries, offset + 40, last)
        encoded = name.encode("utf-16le")[:72]
        entries[offset + 56:offset + 56 + len(encoded)] = encoded
    first_usable = 2 + entry_blocks
    last_usable = blocks - 2 - entry_blocks
    primary_entries = 2
    backup_entries = blocks - 1 - entry_blocks
    primary = make_header(sector, blocks, False, primary_entries, entries, disk_guid,
                          first_usable, last_usable)
    backup = make_header(sector, blocks, True, backup_entries, entries, disk_guid,
                         first_usable, last_usable)
    image = bytearray(blocks * sector)
    mbr = bytearray(512)
    mbr[447:450] = bytes((0, 2, 0))
    mbr[450] = 0xee
    mbr[451:454] = bytes((0xff, 0xff, 0xff))
    put32(mbr, 454, 1)
    put32(mbr, 458, min(blocks - 1, 0xffffffff))
    mbr[510:512] = b"\x55\xaa"
    image[:512] = mbr
    image[sector:sector + sector] = primary
    image[primary_entries * sector:primary_entries * sector + len(entries)] = entries
    image[backup_entries * sector:backup_entries * sector + len(entries)] = entries
    image[(blocks - 1) * sector:(blocks - 1) * sector + sector] = backup
    return image


def images(prefix):
    inner = make_disk(512, 16384, [
        (0, 1024, 2047, "misc", MISC_TYPE, MISC_GUID),
        (1, 2048, 14335, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_INNER)
    result = {}
    result[Path(f"{prefix}-512.img")] = make_disk(512, 32768, [
        (0, 2048, 4095, "misc", MISC_TYPE, MISC_GUID),
        (1, 4096, 28671, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_512)
    result[Path(f"{prefix}-4096.img")] = make_disk(4096, 4096, [
        (0, 256, 511, "misc", MISC_TYPE, MISC_GUID),
        (1, 512, 3583, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_4096)
    mixed = make_disk(512, 32768, [
        (0, 2048, 4095, "misc", MISC_TYPE, MISC_GUID),
        (1, 4096, 20479, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_MIXED)
    mixed[4096 * 512:4096 * 512 + len(inner)] = inner
    result[Path(f"{prefix}-mixed.img")] = mixed
    misaligned = make_disk(512, 32768, [
        (0, 2048, 4095, "misc", MISC_TYPE, MISC_GUID),
        (1, 4097, 20480, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_MISALIGNED)
    misaligned[4097 * 512:4097 * 512 + len(inner)] = inner
    result[Path(f"{prefix}-misaligned.img")] = misaligned
    result[Path(f"{prefix}-minio.img")] = make_disk(512, 32768, [
        (0, 34, 35, "misc", MISC_TYPE, MISC_GUID),
        (1, 40, 28671, "userdata", USERDATA_TYPE, USERDATA_GUID),
    ], GUID_MINIO)
    return result


def main(action, prefix):
    expected = images(prefix)
    if action == "make":
        for path, data in expected.items():
            path.write_bytes(data)
    elif action == "check":
        for path, data in expected.items():
            if not path.is_file() or path.read_bytes() != data:
                raise SystemExit(f"{path}: unexpected disk contents after test")
    else:
        raise SystemExit(f"unknown action: {action}")


if __name__ == "__main__":
    main(*sys.argv[1:3])
