#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import os
import struct
import subprocess
import sys
import tempfile

QUOTA_BLOCK = 1024
QUOTA_HEADER = 16
QUOTA_ENTRY = 72
QUOTA_DEPTH = 4
QUOTA_TREE_ROOT = 1


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def quota_index(qid, depth):
    return (qid >> ((QUOTA_DEPTH - depth - 1) * 8)) & 0xFF


def quota_leaf(data, qid):
    block = QUOTA_TREE_ROOT
    for depth in range(QUOTA_DEPTH):
        offset = block * QUOTA_BLOCK + quota_index(qid, depth) * 4
        if offset + 4 > len(data):
            raise SystemExit(f"quota tree offset out of range for id {qid}")
        block = u32(data, offset)
        if not block:
            raise SystemExit(f"quota id {qid} has no leaf reference")
    if (block + 1) * QUOTA_BLOCK > len(data):
        raise SystemExit(f"quota leaf block {block} is out of range")
    return block


def quota_path(data, qid):
    block = QUOTA_TREE_ROOT
    path = []
    for depth in range(QUOTA_DEPTH):
        offset = block * QUOTA_BLOCK + quota_index(qid, depth) * 4
        if offset + 4 > len(data):
            raise SystemExit(f"quota tree offset out of range for id {qid}")
        path.append((block, quota_index(qid, depth)))
        block = u32(data, offset)
        if not block:
            raise SystemExit(f"quota id {qid} has no leaf reference")
    return path, block


def quota_add_dangling(data):
    path, leaf = quota_path(data, 1000)
    block, index = path[-1]
    offset = block * QUOTA_BLOCK + ((index + 1) & 0xFF) * 4
    if offset + 4 > len(data):
        raise SystemExit("dangling quota reference is out of range")
    if u32(data, offset):
        raise SystemExit("quota id 1001 already has a leaf reference")
    struct.pack_into("<I", data, offset, leaf)


def quota_add_gap(data, leaf):
    offset = leaf * QUOTA_BLOCK
    slots = (QUOTA_BLOCK - QUOTA_HEADER) // QUOTA_ENTRY
    entries = []
    for index in range(slots):
        entry = bytes(data[offset + QUOTA_HEADER + index * QUOTA_ENTRY:
            offset + QUOTA_HEADER + (index + 1) * QUOTA_ENTRY])
        if any(entry):
            entries.append(entry)
    if not entries:
        raise SystemExit(f"quota leaf {leaf} has no entries")
    if len(entries) >= slots:
        raise SystemExit(f"quota leaf {leaf} has no free slot")
    entries.sort(key=lambda entry: struct.unpack_from("<I", entry, 0)[0])
    data[offset + QUOTA_HEADER:offset + QUOTA_BLOCK] = (
        b"\0" * (slots * QUOTA_ENTRY))
    for index, entry in enumerate(entries, start=1):
        start = offset + QUOTA_HEADER + index * QUOTA_ENTRY
        data[start:start + QUOTA_ENTRY] = entry
    struct.pack_into("<H", data, offset + 8, len(entries))
    return [struct.unpack_from("<I", entry, 0)[0] for entry in entries]


def debugfs_bmap(image, ino, logical):
    result = subprocess.run(
        ["debugfs", "-R", f"bmap <{ino}> {logical}", image],
        check=True, text=True, capture_output=True,
    )
    text = result.stdout.strip()
    if not text.isdigit():
        raise SystemExit(f"cannot map quota inode {ino} block {logical}: {text}")
    return int(text)


def patch_quota_file(image, ino, fs_block_size, dangling):
    with tempfile.TemporaryDirectory(prefix="ext-quota-gap.") as work:
        path = os.path.join(work, "quota")
        subprocess.run(
            ["debugfs", "-R", f"dump <{ino}> {path}", image],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        data = bytearray(open(path, "rb").read())
        if dangling:
            quota_add_dangling(data)
        else:
            leaves = {}
            for qid in (0, 1000):
                leaf = quota_leaf(data, qid)
                leaves[leaf] = None
            checked = {}
            for leaf in sorted(leaves):
                checked[leaf] = quota_add_gap(data, leaf)
            for qid in (0, 1000):
                leaf = quota_leaf(data, qid)
                if qid not in checked.get(leaf, ()):
                    raise SystemExit(f"quota leaf {leaf} lost id {qid}")
        fd = os.open(image, os.O_RDWR)
        try:
            for logical in range((len(data) + fs_block_size - 1) // fs_block_size):
                physical = debugfs_bmap(image, ino, logical)
                chunk = bytes(data[logical * fs_block_size:
                    (logical + 1) * fs_block_size])
                os.pwrite(fd, chunk, physical * fs_block_size)
        finally:
            os.close(fd)


def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit("usage: ext-quota-gap.py IMAGE USER_INO GROUP_INO [dangling]")
    image = sys.argv[1]
    dangling = len(sys.argv) == 5 and sys.argv[4] == "dangling"
    if len(sys.argv) == 5 and not dangling:
        raise SystemExit("usage: ext-quota-gap.py IMAGE USER_INO GROUP_INO [dangling]")
    data = open(image, "rb").read()
    fs_block_size = 1024 << u32(data, 1024 + 24)
    for ino in (int(sys.argv[2]), int(sys.argv[3])):
        patch_quota_file(image, ino, fs_block_size, dangling)


if __name__ == "__main__":
    main()
