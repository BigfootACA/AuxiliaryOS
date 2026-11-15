#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate the build-time owner and privilege policy for KIFS entries."""

from fnmatch import fnmatch
import importlib.util
import json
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
        if not pattern.startswith("/"):
            raise SystemExit(f"{path}:{line_number}: path must be absolute")
        try:
            for identifier in (uid, gid):
                if identifier != "-" and not 0 <= int(identifier, 10) < 0xffffffff:
                    raise ValueError("invalid owner or group")
            if mode != "-" and not 0 <= int(mode, 8) <= 0o7777:
                raise ValueError("invalid mode")
        except ValueError as error:
            raise SystemExit(f"{path}:{line_number}: {error}") from error
        if caps != "-":
            raise SystemExit(f"{path}:{line_number}: unapproved file capabilities")
        if label != "-":
            raise SystemExit(f"{path}:{line_number}: unsupported security label")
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

optional = set(sys.argv[4:]) if len(sys.argv) > 3 else set()
for rule in rules:
    if rule[0] not in optional and not any(fnmatch(path, rule[0]) for path, _, _ in entries):
        raise SystemExit(f"fs_config rule matches no KIFS path: {rule[0]}")

for path, kind, mode_text in entries:
    matches = [rule for rule in rules if fnmatch(path, rule[0])]
    if not matches:
        raise SystemExit(f"no fs_config rule for {path}")
    modes = [int(mode_text, 8)] + [int(rule[3], 8) for rule in matches
                                  if rule[3] != "-"]
    for mode in modes:
        if kind != "L" and mode & 0o111 and mode & 0o002:
            raise SystemExit(f"world-writable executable: {path}")
        if kind != "L" and mode & 0o6000:
            raise SystemExit(f"unapproved set-id file: {path}")

print(f"fs_config: {len(entries)} KIFS entries covered")
if len(sys.argv) > 3:
    output = Path(sys.argv[3])
    lines = []
    for pattern, uid, gid, mode, _, _ in rules:
        values = ["UINT32_MAX" if value == "-" else str(int(value, base))
                  for value, base in ((uid, 10), (gid, 10), (mode, 8))]
        lines.append("{" + ", ".join([json.dumps(pattern), *values]) + "},\n")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("".join(lines))
