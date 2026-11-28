#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that the warning policy has one source and drives production Make."""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import shlex
import subprocess


ROOT = Path(__file__).resolve().parent.parent
POLICY = ROOT / "scripts" / "Makefile.warn"
CONSUMERS = (
	ROOT / "scripts" / "probe-toolchain.sh",
	ROOT / "utils" / "test-compiler-policy.py",
)


def read_policy() -> tuple[dict[str, tuple[str, ...]], str]:
	if not POLICY.is_file():
		raise AssertionError(f"missing shared warning policy: {POLICY}")
	entries: dict[str, list[str]] = {"c": [], "c++": []}
	for line in POLICY.read_text(encoding="utf-8").splitlines():
		fields = line.split()
		if len(fields) < 4 or fields[:2] != ["#", "warning-policy"]:
			continue
		if fields[2] not in entries or len(fields) != 4:
			raise AssertionError(f"malformed policy entry: {line}")
		if fields[3] in entries[fields[2]]:
			raise AssertionError(f"duplicate policy entry: {line}")
		entries[fields[2]].append(fields[3])
	return {key: tuple(value) for key, value in entries.items()}, hashlib.sha256(
		POLICY.read_bytes()).hexdigest()


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--work-dir", required=True, type=Path)
	parser.add_argument("--cc", default="aarch64-linux-gnu-gcc")
	parser.add_argument("--cxx", default="aarch64-linux-gnu-g++")
	parser.add_argument("--ccld", default="aarch64-linux-gnu-g++")
	parser.add_argument("--cross-compile", default="aarch64-linux-gnu-")
	args = parser.parse_args()
	try:
		policy, policy_sha = read_policy()
		for consumer in CONSUMERS:
			text = consumer.read_text(encoding="utf-8")
			assert "Makefile.warn" in text, f"consumer does not name shared policy: {consumer}"
			for flag in policy["c"] + policy["c++"]:
				assert flag not in text, f"duplicated flag {flag} in {consumer}"
		command = ["make", "-s", "-C", str(ROOT), f"O={args.work_dir}",
			"ARCH=arm64", f"CC={args.cc}", f"CXX={args.cxx}",
			f"CCLD={args.ccld}", f"CROSS_COMPILE={args.cross_compile}",
			"compiler-policy"]
		result = subprocess.run(command, text=True, capture_output=True,
			check=False)
		assert result.returncode == 0, result.stderr.strip()
		output = {}
		for line in result.stdout.splitlines():
			if "=" in line:
				key, value = line.split("=", 1)
				output[key] = shlex.split(value)
		assert output.get("CC_FAMILY") == ["gcc"], result.stdout
		assert set(policy["c"]).issubset(output.get("C_FLAGS", []))
		assert set(policy["c++"]).issubset(output.get("CXX_FLAGS", []))
	except (AssertionError, OSError, subprocess.SubprocessError) as error:
		print(f"warning-policy: {error}")
		return 1
	print(f"WARNING_POLICY_SHA256={policy_sha}")
	print("warning-policy: one source matched production compiler-policy output")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
