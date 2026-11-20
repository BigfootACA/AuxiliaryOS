#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import struct
import sys


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("block", "inode"):
        raise SystemExit("usage: ext-corrupt-bitmap.py IMAGE block|inode")
    image, kind = sys.argv[1:]
    data = bytearray(open(image, "rb").read())
    block_size = 1024 << u32(data, 1024 + 24)
    first_data = u32(data, 1024 + 20)
    blocks_per_group = u32(data, 1024 + 32)
    inodes_per_group = u32(data, 1024 + 40)
    first_ino = u32(data, 1024 + 84)
    incompat = u32(data, 1024 + 96)
    desc_size = u16(data, 1024 + 254) if incompat & 0x80 else 32
    desc = (first_data + 1) * block_size
    if kind == "block":
        bitmap = u32(data, desc)
        if incompat & 0x80:
            bitmap |= u32(data, desc + 32) << 32
        limit = blocks_per_group
        first_bit = 0
    else:
        bitmap = u32(data, desc + 4)
        if incompat & 0x80:
            bitmap |= u32(data, desc + 36) << 32
        limit = inodes_per_group
        first_bit = first_ino - 1
    base = bitmap * block_size
    raw = bytearray(data[base:base + block_size])
    bit = first_bit
    while bit < limit and raw[bit // 8] & (1 << (bit % 8)):
        bit += 1
    if bit >= limit:
        raise SystemExit(f"no free {kind} bit in group 0")
    raw[bit // 8] |= 1 << (bit % 8)
    data[base:base + block_size] = raw
    with open(image, "wb") as output:
        output.write(data)


if __name__ == "__main__":
    main()
