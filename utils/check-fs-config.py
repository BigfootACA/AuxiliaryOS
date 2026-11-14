#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate the build-time owner and privilege policy for KIFS entries."""

from fnmatch import fnmatch
import importlib.util
from pathlib import Path
import sys

spec = importlib.util.spec_from_file_location(
    "kifs_manifest", Path(__file__).with_name("build-kifs-userspace.py"))
kifs_manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kifs_manifest)


def policies(path):
    result = []
    for line_number, raw in enumerate(Path(path).read_text().splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        fields = line.split()
        if len(fields) != 6:
            raise SystemExit(f"{path}:{line_number}: expected six fields")
        pattern, uid, gid, mode, caps, label = fields
        if uid != "-":
            int(uid, 10)
        if gid != "-":
            int(gid, 10)
        if mode != "-":
            int(mode, 8)
        result.append((pattern, uid, gid, mode, caps, label))
    if not result:
        raise SystemExit(f"{path}: empty policy")
    return result


rules = policies(sys.argv[1])
entries = []
for raw in Path(sys.argv[2]).read_text().splitlines():
    line = kifs_manifest.manifest_line(raw)
    if not line:
        continue
    fields = line.split("\t")
    if len(fields) != 4:
        continue
    path, kind, source, mode = fields
    entries.append((path, kind, mode))

for path, kind, mode_text in entries:
    matches = [rule for rule in rules if fnmatch(path, rule[0])]
    if not matches:
        raise SystemExit(f"no fs_config rule for {path}")
    mode = int(mode_text, 8)
    if kind != "L" and mode & 0o111 and mode & 0o002:
        raise SystemExit(f"world-writable executable: {path}")
    if kind != "L" and mode & 0o6000 and not any(
            "setid" in rule[4].split(",") for rule in matches):
        raise SystemExit(f"unapproved set-id file: {path}")

print(f"fs_config: {len(entries)} KIFS entries covered")
