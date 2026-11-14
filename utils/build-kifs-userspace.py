#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Materialize the kifs userspace manifest below a ramdisk directory."""

import os
from pathlib import Path
import ast
import re
import shutil
import sys


def fail(message):
    print(f"kifs userspace: {message}", file=sys.stderr)
    raise SystemExit(1)


def target_path(root, name):
    if not name.startswith("/") or "\0" in name:
        fail(f"invalid path {name!r}")
    parts = [part for part in name.split("/") if part]
    if any(part in (".", "..") for part in parts):
        fail(f"unsafe path {name!r}")
    return root.joinpath(*parts), parts


def make_writable(root):
    if not root.is_dir():
        return
    for current, _, _ in os.walk(root, topdown=True):
        os.chmod(current, 0o755)


def manifest_line(line):
    literals = re.findall(r'"(?:\\.|[^"\\])*"', line)
    if not literals:
        return ""
    return "".join(ast.literal_eval(item) for item in literals)


def main():
    if len(sys.argv) != 3:
        fail("usage: build-kifs-userspace.py MANIFEST OUTPUT")
    manifest = Path(sys.argv[1])
    root = Path(sys.argv[2])
    make_writable(root)
    entries = []
    seen = set()
    for number, raw in enumerate(manifest.read_text().splitlines(), 1):
        line = manifest_line(raw)
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) != 4:
            fail(f"{manifest}:{number}: malformed entry")
        name, kind, source, mode_text = fields
        path, parts = target_path(root, name)
        if not parts:
            if kind != "D":
                fail(f"{manifest}:{number}: root is not a directory")
            root.mkdir(parents=True, exist_ok=True)
            continue
        if name in seen:
            fail(f"{manifest}:{number}: duplicate path {name}")
        seen.add(name)
        entries.append((number, name, kind, source, mode_text, path, parts))
    for number, name, kind, source, mode_text, path, parts in entries:
        if kind == "D":
            if path.exists() and not path.is_dir():
                path.unlink()
            path.mkdir(parents=True, exist_ok=True)
    for number, name, kind, source, mode_text, path, parts in entries:
        if kind in ("D", "T"):
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        if kind == "F":
            if not source or not Path(source).is_file():
                fail(f"{manifest}:{number}: missing source {source}")
            if path.exists() or path.is_symlink():
                path.unlink()
            shutil.copyfile(source, path)
            path.chmod(int(mode_text, 8))
        elif kind == "L":
            if path.exists() or path.is_symlink():
                path.unlink()
            os.symlink(source, path)
        else:
            fail(f"{manifest}:{number}: unknown entry type {kind!r}")
    for number, name, kind, source, mode_text, path, parts in reversed(entries):
        if kind == "D":
            path.chmod(0o555)


if __name__ == "__main__":
    main()
