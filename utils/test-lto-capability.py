#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that GCC LTO flags and plugin use follow measured capabilities."""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess


ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--work-dir", required=True, type=Path)
	args = parser.parse_args()
	try:
		makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
		probe = (ROOT / "scripts" / "probe-toolchain.sh").read_text(encoding="utf-8")
		assert "gcc-lto-link-flags" in makefile
		assert "compiler_option_supported" in probe
		assert "LTO_COMPILE_FLAGS" in probe
		assert "AR_PLUGIN_FLAGS" in probe
		command = ["make", "-s", "-C", str(ROOT), f"O={args.work_dir}",
			"ARCH=arm64", "CROSS_COMPILE=aarch64-linux-gnu-",
			"CC=/usr/bin/aarch64-linux-gnu-gcc",
			"CXX=/usr/bin/aarch64-linux-gnu-g++",
			"CCLD=/usr/bin/aarch64-linux-gnu-g++", "LTO=1",
			"full_defconfig", "toolchain-check"]
		result = subprocess.run(command, text=True, capture_output=True,
			check=False)
		assert result.returncode == 0, result.stderr.strip()
		info = (args.work_dir / ".toolchain-info").read_text(encoding="utf-8")
		fields = {}
		for line in info.splitlines():
			if "=" in line:
				key, value = line.split("=", 1)
				fields[key] = value
		assert fields.get("LTO_MODE") == "gcc"
		assert fields.get("LTO_COMPILE_FLAGS", "").startswith("-flto=")
		assert fields.get("LTO_LINK_FLAGS", "").startswith("-flto=")
		assert "LTO_PLUGIN" in fields
		assert "AR_PLUGIN_FLAGS" in fields
		assert "RANLIB_PLUGIN_FLAGS" in fields
		assert "NM_PLUGIN_FLAGS" in fields
	except (AssertionError, OSError, subprocess.SubprocessError) as error:
		print(f"lto-capability: {error}")
		return 1
	print("lto-capability: measured GCC flags, plugin, archive, ranlib, nm, and link")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
