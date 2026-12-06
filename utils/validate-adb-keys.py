#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate an Android adb_keys public-key file."""

import base64
from pathlib import Path
import sys


def validate(path):
    try:
        data = path.read_bytes()
    except OSError as error:
        print(f"ADB_KEYS: cannot read {path}: {error}", file=sys.stderr)
        return 1
    return validate_data(data, path)


def validate_data(data, path):
    if len(data) > 32768:
        print(f"ADB_KEYS: {path}: file exceeds the 32768-byte auth limit",
              file=sys.stderr)
        return 1

    for number, line in enumerate(data.split(b"\n"), 1):
        if line.endswith(b"\r"):
            line = line[:-1]
        if not line:
            continue
        key, tail = line[:700], line[700:]
        if len(key) != 700 or key[-1:] != b"=":
            reason = "expected a 700-character Android public key"
        elif tail and tail[:1] not in (b" ", b"\t", b"\r"):
            reason = "expected whitespace before the optional comment"
        elif any(byte < 32 or byte > 126 for byte in tail[1:]):
            reason = "comment must contain printable ASCII characters"
        else:
            try:
                decoded = base64.b64decode(key, validate=True)
            except ValueError:
                reason = "public key is not valid base64"
            else:
                if (len(decoded) != 524 or base64.b64encode(decoded) != key or
                        decoded[:4] != b"\x40\x00\x00\x00"):
                    reason = "public key must decode to the 524-byte ADB format"
                else:
                    continue
        print(f"ADB_KEYS: {path}:{number}: {reason}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: validate-adb-keys.py FILE", file=sys.stderr)
        sys.exit(2)
    sys.exit(validate(Path(sys.argv[1])))
