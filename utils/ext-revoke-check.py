#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later

import re
import struct
import subprocess
import sys

MAGIC = 0xC03B3998
REVOKE = 5
LATEST = b"REVOKE-C-LATEST!"
OLDER = b"REVOKE-A-OLDER!!"
SAME = b"REVOKE-D-SAME!!!"


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def be32(data, offset):
    return struct.unpack_from(">I", data, offset)[0]


def journal_extents(image):
    result = subprocess.run(
        ["debugfs", "-R", "stat <8>", image],
        check=True, text=True, capture_output=True,
    )
    extents = []
    for line in result.stdout.splitlines():
        for match in re.finditer(r"\((\d+)-(\d+)\):(\d+)-(\d+)", line):
            first, last, physical, _ = map(int, match.groups())
            extents.append((first, last, physical))
    if not extents:
        raise RuntimeError("cannot parse journal extents")
    return extents


def journal_block(extents, logical):
    for first, last, physical in extents:
        if first <= logical <= last:
            return physical + logical - first
    raise RuntimeError(f"journal block {logical} is not mapped")


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: ext-revoke-check.py IMAGE")
    image = sys.argv[1]
    data = open(image, "rb").read()
    block_size = 1024 << u32(data, 1024 + 24)
    extents = journal_extents(image)
    revokes = {}
    for first, last, _ in extents:
        for logical in range(first, last + 1):
            raw = data[journal_block(extents, logical) * block_size:
                       (journal_block(extents, logical) + 1) * block_size]
            if be32(raw, 0) == MAGIC and be32(raw, 4) == REVOKE:
                revokes[be32(raw, 8)] = be32(raw, 16)
    if 1 not in revokes or 3 not in revokes:
        raise SystemExit("journal is missing its revoke records")
    home = revokes[1]
    payload = data[home * block_size:(home + 1) * block_size]
    if not payload.startswith(LATEST) or payload.startswith(OLDER):
        raise SystemExit("revoke replay did not apply the later block reuse")
    same_home = revokes[3]
    same_payload = data[same_home * block_size:(same_home + 1) * block_size]
    if same_payload.startswith(SAME):
        raise SystemExit("same-sequence revoke record was ignored")


if __name__ == "__main__":
    main()
