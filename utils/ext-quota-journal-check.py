#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import re
import struct
import subprocess
import sys

MAGIC = 0xC03B3998
DESCRIPTOR = 1
SAME_UUID = 2
LAST_TAG = 8


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def be16(data, offset):
    return struct.unpack_from(">H", data, offset)[0]


def be32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def extents(image, inode):
    result = subprocess.run(
        ["debugfs", "-R", f"stat <{inode}>", image],
        check=True, text=True, capture_output=True,
    )
    found = []
    for line in result.stdout.splitlines():
        for match in re.finditer(r"\((\d+)-(\d+)\):(\d+)-(\d+)", line):
            first, last, physical, physical_last = map(int, match.groups())
            if physical_last - physical != last - first:
                raise RuntimeError("inode extent is not contiguous")
            found.append((first, last, physical))
    return found


def journal_block(found, logical):
    for first, last, physical in found:
        if first <= logical <= last:
            return physical + logical - first
    raise RuntimeError(f"journal block {logical} is not mapped")


def blocks(found):
    return {
        physical + logical - first
        for first, last, physical in found
        for logical in range(first, last + 1)
    }


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: ext-quota-journal-check.py IMAGE")
    image = sys.argv[1]
    data = open(image, "rb").read()
    block_size = 1024 << u32(data, 1024 + 24)
    usr = u32(data, 1024 + 576)
    grp = u32(data, 1024 + 580)
    if not usr and not grp:
        raise SystemExit("filesystem has no user/group quota inodes")
    quota_blocks = set()
    for inode in (usr, grp):
        if inode:
            quota_blocks |= blocks(extents(image, inode))
    journal = extents(image, 8)
    journal0 = data[journal_block(journal, 0) * block_size:
                    (journal_block(journal, 0) + 1) * block_size]
    tag_size = 12 if be32(journal0, 40) & 2 else 8
    for first, last, _ in journal:
        for logical in range(first, last + 1):
            raw = data[journal_block(journal, logical) * block_size:
                       (journal_block(journal, logical) + 1) * block_size]
            if be32(raw, 0) != MAGIC or be32(raw, 4) != DESCRIPTOR:
                continue
            offset = 12
            while offset + tag_size <= block_size:
                tag = raw[offset:offset + tag_size]
                home = be32(tag, 0)
                if tag_size == 12:
                    home |= be32(tag, 8) << 32
                if home in quota_blocks:
                    return
                flags = be16(tag, 6)
                offset += tag_size
                if not flags & SAME_UUID:
                    offset += 16
                if flags & LAST_TAG:
                    break
    raise SystemExit("quota metadata never entered the JBD2 transaction")


if __name__ == "__main__":
    main()
