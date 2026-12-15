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


def choose_free_block(data, block_size, blocks_count, journal_blocks, skip=()):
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
        if block not in journal_blocks and block not in skip:
            return block
    raise RuntimeError("no free data block for revoke fixture")


def write_header(raw, kind, sequence):
    put_be32(raw, 0, MAGIC)
    put_be32(raw, 4, kind)
    put_be32(raw, 8, sequence)


def write_commit(image, extents, logical, sequence, block_size):
    commit = bytearray(block_size)
    write_header(commit, COMMIT, sequence)
    image[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = commit
    return logical + 1


def write_descriptor(image, extents, logical, home, payload, sequence, block_size,
                     commit=True, tag_size=8):
    raw = bytearray(block_size)
    write_header(raw, DESCRIPTOR, sequence)
    put_be32(raw, 12, home)
    struct.pack_into(">H", raw, 18, FLAG_SAME_UUID | FLAG_LAST_TAG)
    if tag_size == 12:
        put_be32(raw, 20, home >> 32)
    image[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = raw
    image[journal_block(extents, logical + 1) * block_size:
          (journal_block(extents, logical + 1) + 1) * block_size] = payload
    logical += 2
    if commit:
        return write_commit(image, extents, logical, sequence, block_size)
    return logical


def write_revoke(image, extents, logical, home, sequence, block_size,
                 commit=True, record_size=4):
    revoke = bytearray(block_size)
    write_header(revoke, REVOKE, sequence)
    put_be32(revoke, 12, 16 + record_size)
    if record_size == 8:
        struct.pack_into(">Q", revoke, 16, home)
    else:
        put_be32(revoke, 16, home)
    image[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = revoke
    logical += 1
    if commit:
        return write_commit(image, extents, logical, sequence, block_size)
    return logical


def set_recovery(superblock):
    state = u16(superblock, 58) & ~1
    struct.pack_into("<H", superblock, 58, state)
    incompat = u32(superblock, 96) | 4
    struct.pack_into("<I", superblock, 96, incompat)
    struct.pack_into("<I", superblock, 1020,
                     crc32c(0xFFFFFFFF, superblock[:1020]))


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit("usage: ext-revoke-image.py IMAGE [64bit]")
    image_path = sys.argv[1]
    mode64 = len(sys.argv) == 3 and sys.argv[2] == "64bit"
    if len(sys.argv) == 3 and not mode64:
        raise SystemExit("usage: ext-revoke-image.py IMAGE [64bit]")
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
    home2 = choose_free_block(data, block_size, blocks_count, journal_blocks, {home})
    journal0 = data[
        journal_block(extents, 0) * block_size:
        (journal_block(extents, 0) + 1) * block_size
    ]
    if mode64:
        reuse = bytearray(block_size)
        reuse[0:16] = b"REUSE-DATA-NEW!"
        data[home * block_size:(home + 1) * block_size] = reuse
        old = bytearray(block_size)
        old[0:14] = b"OLD-METADATA!!"
        logical = write_descriptor(data, extents, 1, home, old, 1, block_size,
                                   tag_size=12)
        write_revoke(data, extents, logical, home, 2, block_size,
                     record_size=8)
        put_be32(journal0, 40, be32(journal0, 40) | 2)
        sequence = 1
    else:
        sequence = 0xffffffff
        sequence_b = 0
        sequence_c = 1
        sequence_d = 2
        marker_a = bytearray(block_size)
        marker_c = bytearray(block_size)
        marker_d = bytearray(block_size)
        marker_a[0:16] = b"REVOKE-A-OLDER!!"
        marker_c[0:16] = b"REVOKE-C-LATEST!"
        marker_d[0:16] = b"REVOKE-D-SAME!!!"
        logical = write_descriptor(data, extents, 1, home, marker_a, sequence, block_size)
        logical = write_revoke(data, extents, logical, home, sequence_b, block_size)
        logical = write_descriptor(data, extents, logical, home, marker_c, sequence_c, block_size)
        logical = write_descriptor(data, extents, logical, home2, marker_d,
                                   sequence_d, block_size, commit=False)
        logical = write_revoke(data, extents, logical, home2, sequence_d,
                               block_size, commit=False)
        write_commit(data, extents, logical, sequence_d, block_size)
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
