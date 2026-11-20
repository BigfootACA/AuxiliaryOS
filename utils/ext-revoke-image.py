#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import re
import struct
import subprocess
import sys

MAGIC = 0xC03B3998
DESCRIPTOR = 1
COMMIT = 2
REVOKE = 5
FLAG_SAME_UUID = 2
FLAG_LAST_TAG = 8


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def be32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def put_be32(data, offset, value):
    struct.pack_into(">I", data, offset, value)


def crc32c(crc, data):
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc


def journal_extents(image):
    result = subprocess.run(
        ["debugfs", "-R", "stat <8>", image],
        check=True, text=True, capture_output=True,
    )
    extents = []
    for line in result.stdout.splitlines():
        for match in re.finditer(r"\((\d+)-(\d+)\):(\d+)-(\d+)", line):
            first, last, physical, physical_last = map(int, match.groups())
            if physical_last - physical != last - first:
                raise RuntimeError("journal extent is not contiguous")
            extents.append((first, last, physical))
    if not extents:
        raise RuntimeError("cannot parse journal extents")
    return extents


def journal_block(extents, logical):
    for first, last, physical in extents:
        if first <= logical <= last:
            return physical + logical - first
    raise RuntimeError(f"journal block {logical} is not mapped")


def choose_free_block(data, block_size, blocks_count, journal_blocks):
    first_data = u32(data, 1024 + 20)
    desc = (first_data + 1) * block_size
    incompat = u32(data, 1024 + 96)
    bitmap = u32(data, desc)
    if incompat & 0x80:
        bitmap |= u32(data, desc + 32) << 32
    bitmap_raw = data[bitmap * block_size:(bitmap + 1) * block_size]
    for bit in range(64, min(blocks_count - first_data, len(bitmap_raw) * 8)):
        if bitmap_raw[bit // 8] & (1 << (bit % 8)):
            continue
        block = first_data + bit
        if block not in journal_blocks:
            return block
    raise RuntimeError("no free data block for revoke fixture")


def write_header(raw, kind, sequence):
    put_be32(raw, 0, MAGIC)
    put_be32(raw, 4, kind)
    put_be32(raw, 8, sequence)


def write_descriptor(image, extents, logical, home, payload, sequence, block_size):
    raw = bytearray(block_size)
    write_header(raw, DESCRIPTOR, sequence)
    put_be32(raw, 12, home)
    struct.pack_into(">H", raw, 18, FLAG_SAME_UUID | FLAG_LAST_TAG)
    image[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = raw
    image[journal_block(extents, logical + 1) * block_size:
          (journal_block(extents, logical + 1) + 1) * block_size] = payload
    commit = bytearray(block_size)
    write_header(commit, COMMIT, sequence)
    image[journal_block(extents, logical + 2) * block_size:
          (journal_block(extents, logical + 2) + 1) * block_size] = commit


def write_revoke(image, extents, logical, home, sequence, block_size):
    revoke = bytearray(block_size)
    write_header(revoke, REVOKE, sequence)
    put_be32(revoke, 12, 20)
    put_be32(revoke, 16, home)
    image[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = revoke
    commit = bytearray(block_size)
    write_header(commit, COMMIT, sequence)
    image[journal_block(extents, logical + 1) * block_size:
          (journal_block(extents, logical + 1) + 1) * block_size] = commit


def set_recovery(superblock):
    state = u16(superblock, 58) & ~1
    struct.pack_into("<H", superblock, 58, state)
    incompat = u32(superblock, 96) | 4
    struct.pack_into("<I", superblock, 96, incompat)
    struct.pack_into("<I", superblock, 1020,
                     crc32c(0xFFFFFFFF, superblock[:1020]))


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: ext-revoke-image.py IMAGE")
    image_path = sys.argv[1]
    data = bytearray(open(image_path, "rb").read())
    block_size = 1024 << u32(data, 1024 + 24)
    blocks_count = u32(data, 1024 + 4)
    if u32(data, 1024 + 96) & 0x80:
        blocks_count |= u32(data, 1024 + 336) << 32
    extents = journal_extents(image_path)
    journal_blocks = {
        block for first, last, physical in extents
        for block in range(physical, physical + last - first + 1)
    }
    home = choose_free_block(data, block_size, blocks_count, journal_blocks)
    journal0 = data[
        journal_block(extents, 0) * block_size:
        (journal_block(extents, 0) + 1) * block_size
    ]
    sequence = 0xffffffff
    sequence_b = 1
    sequence_c = 2
    marker_a = bytearray(block_size)
    marker_c = bytearray(block_size)
    marker_a[0:16] = b"REVOKE-A-OLDER!!"
    marker_c[0:16] = b"REVOKE-C-LATEST!"
    write_descriptor(data, extents, 1, home, marker_a, sequence, block_size)
    write_revoke(data, extents, 4, home, sequence_b, block_size)
    write_descriptor(data, extents, 6, home, marker_c, sequence_c, block_size)
    put_be32(journal0, 24, sequence)
    put_be32(journal0, 28, 1)
    data[journal_block(extents, 0) * block_size:
         (journal_block(extents, 0) + 1) * block_size] = journal0
    superblock = bytearray(data[1024:2048])
    set_recovery(superblock)
    data[1024:2048] = superblock
    with open(image_path, "wb") as output:
        output.write(data)
    print(home)


if __name__ == "__main__":
    main()
