#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create and fingerprint Windows metadata on a mounted NTFS test volume."""

import hashlib
import json
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys

NAME = "文件-🙂.txt"
LONG = Path(*(["component-" + "x" * 90] * 4)) / NAME
ACL = "system.ntfs_acl"
REPARSE = "system.ntfs_reparse_data"
STREAM = "user.test-stream"


def create(root):
    (root / LONG.parent).mkdir(parents=True)
    (root / LONG).write_bytes(b"UTF-8 name and path longer than 260 characters\n")
    original = root / "original.txt"
    original.write_bytes(b"unnamed data stream\n")
    original.chmod(0o640)
    os.setxattr(original, STREAM, b"named data stream\x00\x01\xff")
    os.link(original, root / "hard-link.txt")
    with (root / "sparse.bin").open("wb") as f:
        f.write(b"first extent\n")
        f.seek(8 * 1024 * 1024)
        f.write(b"last extent\n")
    os.symlink("original.txt", root / "relative-link")
    # Compressible mixed data large enough to make a two-part split WIM.
    for n in range(4):
        (root / f"payload-{n}.bin").write_bytes(
            hashlib.shake_256(bytes([n])).digest(800 * 1024) * 2)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def ntfs_xattr(path, name):
    return subprocess.check_output(["getfattr", "-h", "--only-values", "-n", name, path])


def manifest(root):
    result = {}
    for path in sorted(root.rglob("*")):
        if any(p.startswith("$") for p in path.relative_to(root).parts):
            continue
        st = path.lstat()
        record = {"type": stat.S_IFMT(st.st_mode)}
        if stat.S_ISREG(st.st_mode):
            record["size"] = st.st_size
            record["sha256"] = digest(path)
        if stat.S_ISLNK(st.st_mode):
            record["target"] = os.readlink(path)
        result[str(path.relative_to(root))] = record

    original = root / "original.txt"
    st = original.stat()
    assert st.st_ino == (root / "hard-link.txt").stat().st_ino and st.st_nlink == 2
    assert (root / "sparse.bin").stat().st_blocks * 512 < 1024 * 1024
    assert str(LONG) in result
    result["original.txt"]["stream"] = os.getxattr(original, STREAM).hex()
    result["original.txt"]["security_descriptor"] = ntfs_xattr(original, ACL).hex()
    data = ntfs_xattr(root / "relative-link", REPARSE)
    assert len(data) > 8 and struct.unpack_from("<I", data)[0] != 0
    result["relative-link"]["reparse_data"] = data.hex()
    print(json.dumps(result, ensure_ascii=False, indent=2, sort_keys=True))


if __name__ == "__main__":
    mode, directory = sys.argv[1:]
    if mode == "create":
        create(Path(directory))
    elif mode == "manifest":
        manifest(Path(directory))
    else:
        sys.exit(f"invalid mode: {mode}")
