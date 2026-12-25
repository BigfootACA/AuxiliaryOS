#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Write the fixed AUXBACK1 vectors of the backup selftest.

Encoded here rather than with libbackup, so the vectors stay an independent
check of its encoder.  The layout is that of include/stdc/ipcbus-value.h.
"""

import argparse
import hashlib
import pathlib
import struct

INTEGER_SMALL = 3 | 1 << 8
STRING = 5
BLOB = 6
ARRAY = 7
MAP = 8


def pad(data):
    return data + bytes(-len(data) % 8)


def value(item):
    if isinstance(item, int):
        return struct.pack("<Ii", INTEGER_SMALL, item)
    if isinstance(item, str):
        text = item.encode()
        return pad(struct.pack("<II", STRING, len(text)) + text + b"\0")
    if isinstance(item, bytes):
        return pad(struct.pack("<II", BLOB, len(item)) + item)
    keys = None
    if isinstance(item, dict):
        keys = [key.encode() for key in item]
        entries = [
            pad(struct.pack("<I", len(key)) + key + b"\0") + value(child)
            for key, child in zip(keys, item.values())
        ]
    else:
        entries = [value(child) for child in item]
    body = b""
    index = []
    for entry in entries:
        index.append(16 + len(body))
        body += entry
    if keys is not None:
        index += sorted(range(len(keys)), key=keys.__getitem__)
    table = pad(struct.pack("<%dI" % len(index), *index))
    start = 16 + len(body)
    kind = ARRAY if keys is None else MAP
    header = struct.pack("<IIII", kind, len(entries), start + len(table), start)
    return header + body + table


def archive(root):
    body = value(root)
    data = b"AUXBACK1" + struct.pack("<I", len(body)) + body
    return data + hashlib.sha256(data).digest()


def vectors():
    return {
        "empty-settings.auxback": archive(
            {"kind": "mime-defaults", "owner": 1000, "entries": []}),
        "app.auxback": archive({
            "kind": "app",
            "owner": 1000,
            "id": "notes.app",
            "signer": "fixture-signer",
            "code": 7,
            "packageHash": "0123456789abcdef" * 4,
            "data": b"\x00\xffA\x00\x7f",
        }),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default = pathlib.Path(__file__).parent.parent / "user/backup-test/vectors"
    parser.add_argument("output", type=pathlib.Path, nargs="?", default=default)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    for name, data in vectors().items():
        (args.output / name).write_bytes(data)


if __name__ == "__main__":
    main()
