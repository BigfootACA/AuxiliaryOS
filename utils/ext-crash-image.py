#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

MAGIC = 0xC03B3998
DESCRIPTOR = 1
COMMIT = 2
FLAG_ESCAPE = 1
FLAG_SAME_UUID = 2
FLAG_LAST_TAG = 8


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def be16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def be32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def put_be16(data, offset, value):
    struct.pack_into(">H", data, offset, value)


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
        raise RuntimeError("cannot parse the internal journal extents")
    return extents


def journal_block(extents, logical):
    for first, last, physical in extents:
        if first <= logical <= last:
            return physical + logical - first
    raise RuntimeError(f"journal block {logical} is not mapped")


def crash_inode(image):
    result = subprocess.run(
        ["debugfs", "-R", "stat /crash.txt", image],
        check=True, text=True, capture_output=True,
    )
    match = re.search(r"Inode:\s*(\d+)", result.stdout)
    if not match:
        raise RuntimeError("cannot parse the crash fixture inode")
    return int(match.group(1))


def update_super_csum(data):
    superblock = bytearray(data[1024:2048])
    if u32(superblock, 100) & 0x400:
        struct.pack_into("<I", superblock, 1020,
                         crc32c(0xFFFFFFFF, superblock[:1020]))
    data[1024:2048] = superblock


def changed_blocks(before, after, block_size, blocks_count):
    changed = []
    for block in range(blocks_count):
        offset = block * block_size
        if before[offset:offset + block_size] != after[offset:offset + block_size]:
            changed.append(block)
    return changed


def build_transaction(crash, home, extents, changed, block_size):
    journal0 = bytearray(crash[
        journal_block(extents, 0) * block_size:
        (journal_block(extents, 0) + 1) * block_size
    ])
    if be32(journal0, 0) != MAGIC:
        raise RuntimeError("internal journal has no valid superblock")
    sequence = be32(journal0, 24)
    incompat = be32(journal0, 40)
    tag_size = 12 if incompat & 2 else 8
    capacity = (block_size - 12) // tag_size
    if len(changed) > capacity:
        raise RuntimeError("changed metadata does not fit one descriptor")
    descriptor = bytearray(block_size)
    put_be32(descriptor, 0, MAGIC)
    put_be32(descriptor, 4, DESCRIPTOR)
    put_be32(descriptor, 8, sequence)
    for index, block in enumerate(changed):
        tag = 12 + index * tag_size
        data = home[block * block_size:(block + 1) * block_size]
        flags = FLAG_SAME_UUID
        if be32(data, 0) == MAGIC:
            flags |= FLAG_ESCAPE
        if index + 1 == len(changed):
            flags |= FLAG_LAST_TAG
        put_be32(descriptor, tag, block)
        put_be16(descriptor, tag + 6, flags)
        if tag_size == 12:
            put_be32(descriptor, tag + 8, block >> 32)
    logical = 1
    crash[journal_block(extents, logical) * block_size:
          (journal_block(extents, logical) + 1) * block_size] = descriptor
    logical += 1
    for block in changed:
        data = bytearray(home[block * block_size:(block + 1) * block_size])
        if be32(data, 0) == MAGIC:
            data[0:4] = b"\0\0\0\0"
        physical = journal_block(extents, logical)
        crash[physical * block_size:(physical + 1) * block_size] = data
        logical += 1
    commit = bytearray(block_size)
    put_be32(commit, 0, MAGIC)
    put_be32(commit, 4, COMMIT)
    put_be32(commit, 8, sequence)
    physical = journal_block(extents, logical)
    crash[physical * block_size:(physical + 1) * block_size] = commit
    put_be32(journal0, 24, sequence)
    put_be32(journal0, 28, 1)
    physical = journal_block(extents, 0)
    crash[physical * block_size:(physical + 1) * block_size] = journal0
    return sequence


def set_recovery(superblock):
    state = u16(superblock, 58)
    state &= ~1
    struct.pack_into("<H", superblock, 58, state)
    incompat = u32(superblock, 96) | 4
    struct.pack_into("<I", superblock, 96, incompat)
    struct.pack_into("<I", superblock, 1020,
                     crc32c(0xFFFFFFFF, superblock[:1020]))


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: ext-crash-image.py IMAGE PAYLOAD")
    image, payload = sys.argv[1:]
    work = tempfile.mkdtemp(prefix="ext-crash-", dir=os.path.dirname(image) or ".")
    after = os.path.join(work, "after.img")
    entry = os.path.join(work, "entry")
    try:
        shutil.copyfile(image, after)
        subprocess.run(
            ["debugfs", "-w", "-R", f"write {payload} /crash.txt", after],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        orphan = crash_inode(after)
        before_data = open(image, "rb").read()
        after_data = bytearray(open(after, "rb").read())
        struct.pack_into("<I", after_data, 1024 + 232, orphan)
        update_super_csum(after_data)
        after_bytes = bytes(after_data)
        block_size = 1024 << u32(before_data, 1024 + 24)
        blocks_count = u32(before_data, 1024 + 4)
        if u32(before_data, 1024 + 96) & 0x80:
            blocks_count |= u32(before_data, 1024 + 336) << 32
        extents = journal_extents(after)
        changed = changed_blocks(before_data, after_bytes, block_size,
                                 blocks_count)
        if not changed:
            raise RuntimeError("debugfs changed no metadata")
        crash = bytearray(before_data)
        build_transaction(crash, after_bytes, extents, changed, block_size)
        superblock = bytearray(crash[1024:2048])
        set_recovery(superblock)
        crash[1024:2048] = superblock
        with open(image, "wb") as output:
            output.write(crash)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
