#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that a driver overlay leaves immutable KIFS aliases intact."""

import importlib.util
from pathlib import Path
import stat
import subprocess
import sys


TOPDIR = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location(
	"build_kifs_userspace", TOPDIR / "utils/build-kifs-userspace.py")
KIFS = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(KIFS)


def immutable_manifest_entries(path: Path) -> dict[str, tuple[str, int, str]]:
	entries = {}
	for raw in path.read_text().splitlines():
		line = KIFS.manifest_line(raw)
		if not line:
			continue
		name, kind, _source, mode = line.rstrip("\n").split("\t")
		if kind == "F" and int(mode, 8) & 0o222:
			continue
		if kind not in ("F", "L"):
			continue
		alias = name if name.startswith("/etc/") else "/usr" + name
		entries[alias.lstrip("/")] = (kind, int(mode, 8),
			"userspace" + name)
	return entries


def immutable_aliases(path: Path) -> set[str]:
	return set(immutable_manifest_entries(path))


def archive_entries(path: Path) -> dict[str, tuple[str, int]]:
	result = subprocess.run(
		["cpio", "-itv", "--quiet"],
		input=path.read_bytes(), stdout=subprocess.PIPE,
		stderr=subprocess.PIPE, check=True,
	)
	entries = {}
	for line in result.stdout.decode().splitlines():
		fields = line.split()
		if len(fields) < 9 or fields[0][0] not in "-dl":
			continue
		permissions = fields[0][1:10]
		mode = 0
		for offset, bits in enumerate((0o400, 0o200, 0o100,
			0o040, 0o020, 0o010, 0o004, 0o002, 0o001)):
			if permissions[offset] not in "-":
				mode |= bits
		name = fields[-3] if "->" in fields else fields[-1]
		entries[name] = (fields[0][0], mode)
	return entries


def strip_tree(root: Path, manifest: Path) -> int:
	removed = 0
	for name in immutable_aliases(manifest):
		path = root / name
		if path.is_symlink() or path.is_file():
			parent = path.parent
			parent_mode = stat.S_IMODE(parent.stat().st_mode)
			parent.chmod(parent_mode | 0o700)
			try:
				path.unlink()
			finally:
				parent.chmod(parent_mode)
			removed += 1
	print(f"driver tree: removed {removed} immutable KIFS overlays")
	return 0


def main() -> int:
	if len(sys.argv) == 4 and sys.argv[1] == "--strip-tree":
		return strip_tree(Path(sys.argv[2]), Path(sys.argv[3]))
	if len(sys.argv) != 3:
		print(f"usage: {sys.argv[0]} [--strip-tree ROOT] DRIVER_CPIO KIFS_MANIFEST", file=sys.stderr)
		return 2
	archive, manifest = map(Path, sys.argv[1:])
	entries = archive_entries(archive)
	manifest_entries = immutable_manifest_entries(manifest)
	duplicate = sorted(set(manifest_entries) & entries.keys())
	if duplicate:
		print("immutable KIFS aliases overlaid in driver cpio:", file=sys.stderr)
		for path in duplicate:
			kind, mode = entries[path]
			print(f"  {path} ({kind}, {mode:04o})", file=sys.stderr)
		return 1
	if any(name == "userspace" or name.startswith("userspace/")
			for name in entries):
		mismatch = []
		for alias, (kind, mode, source) in manifest_entries.items():
			actual = entries.get(source)
			if actual is None or actual[1] != mode:
				actual_mode = "missing" if actual is None else f"{actual[1]:04o}"
				mismatch.append(f"{source} ({actual_mode}, expected {mode:04o})")
		if mismatch:
			print("external KIFS alias modes do not match manifest:", file=sys.stderr)
			for path in mismatch:
				print(f"  {path}", file=sys.stderr)
			return 1
	print("driver cpio: no immutable KIFS aliases overlaid")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
