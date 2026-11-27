#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that a driver overlay leaves immutable KIFS aliases intact."""

import importlib.util
from pathlib import Path
import subprocess
import sys


TOPDIR = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location(
	"build_kifs_userspace", TOPDIR / "utils/build-kifs-userspace.py")
KIFS = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(KIFS)


def immutable_aliases(path: Path) -> set[str]:
	aliases = set()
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
		aliases.add(alias.lstrip("/"))
	return aliases


def archive_regular_paths(path: Path) -> set[str]:
	result = subprocess.run(
		["cpio", "-itv", "--quiet"],
		input=path.read_bytes(), stdout=subprocess.PIPE,
		stderr=subprocess.PIPE, check=True,
	)
	paths = set()
	for line in result.stdout.decode().splitlines():
		fields = line.split()
		if len(fields) >= 9 and fields[0].startswith("-"):
			paths.add(fields[-1])
	return paths


def strip_tree(root: Path, manifest: Path) -> int:
	removed = 0
	for name in immutable_aliases(manifest):
		path = root / name
		if path.is_symlink() or path.is_file():
			path.unlink()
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
	duplicate = sorted(immutable_aliases(manifest) & archive_regular_paths(archive))
	if duplicate:
		print("immutable KIFS aliases overlaid in driver cpio:", file=sys.stderr)
		for path in duplicate:
			print(f"  {path}", file=sys.stderr)
		return 1
	print("driver cpio: no immutable KIFS aliases overlaid")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
