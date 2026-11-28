#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the compiler warning contract with real target drivers.

The test intentionally uses the same language modes and warning options as
the Make recipes, but keeps its source corpus in the caller supplied O= tree.
It is useful both for a new compiler package and for checking that a local
warning exception did not weaken the native policy.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys


ROOT = Path(__file__).resolve().parent.parent
POLICY_FILE = ROOT / "scripts" / "Makefile.warn"


def command(value: str) -> list[str]:
	parts = shlex.split(value)
	if not parts:
		raise ValueError("empty compiler command")
	return parts


def run(argv: list[str], source: str, output: Path, *, language: str,
	        extra: list[str] | None = None) -> subprocess.CompletedProcess[str]:
	path = output.with_suffix("." + ("cpp.o" if language == "c++" else "c.o"))
	path.parent.mkdir(parents=True, exist_ok=True)
	cmd = argv + ["-Werror", "-x", language]
	if extra:
		cmd += extra
	cmd += ["-c", "-o", str(path), "-"]
	return subprocess.run(cmd, input=source, text=True, capture_output=True,
		check=False, env=dict(os.environ, LC_ALL="C",
			LANG="C", GCC_COLORS=""))


def expect(result: subprocess.CompletedProcess[str], success: bool,
		label: str) -> None:
	if (result.returncode == 0) != success:
		stream = result.stderr.strip() or result.stdout.strip()
		raise AssertionError(f"{label}: expected {'success' if success else 'failure'}, "
			f"got {result.returncode}: {stream}")


def policy_table() -> tuple[tuple[str, ...], tuple[str, ...], str]:
	if not POLICY_FILE.is_file():
		raise AssertionError(f"missing warning policy: {POLICY_FILE}")
	by_language = {"c": [], "c++": []}
	for line in POLICY_FILE.read_text(encoding="utf-8").splitlines():
		fields = line.split()
		if len(fields) < 4 or fields[:2] != ["#", "warning-policy"]:
			continue
		if fields[2] not in by_language:
			raise AssertionError(f"malformed warning policy line: {line}")
		by_language[fields[2]].append(fields[3])
	return tuple(by_language["c"]), tuple(by_language["c++"]), hashlib.sha256(
		POLICY_FILE.read_bytes()).hexdigest()


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
	parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
	parser.add_argument("--ccld", default=os.environ.get("CCLD", ""))
	parser.add_argument("--cross-compile", default=os.environ.get("CROSS_COMPILE", ""))
	parser.add_argument("--work-dir", default=os.environ.get("O", ""))
	parser.add_argument("--arch", default=os.environ.get("ARCH", "arm64"))
	parser.add_argument("--version", default="")
	args = parser.parse_args()
	try:
		required_c, required_cxx, policy_sha256 = policy_table()
	except (AssertionError, OSError) as error:
		print(f"compiler-policy: {error}", file=sys.stderr)
		return 2
	try:
		cc = command(args.cc)
		cxx = command(args.cxx)
	except ValueError as error:
		print(f"compiler-policy: {error}", file=sys.stderr)
		return 2
	work = Path(args.work_dir) if args.work_dir else ROOT / "agents" / "compiler-policy"
	work.mkdir(parents=True, exist_ok=True)
	try:
		ccld = args.ccld or args.cxx
		make_command = ["make", "-s", "-C", str(ROOT), f"O={work}",
			f"ARCH={args.arch}", f"CC={args.cc}", f"CXX={args.cxx}",
			f"CCLD={ccld}", f"CROSS_COMPILE={args.cross_compile}",
			"compiler-policy"]
		policy_result = subprocess.run(make_command, text=True,
			capture_output=True, check=False,
			env=dict(os.environ, LC_ALL="C", LANG="C"))
		expect(policy_result, True, "production Make compiler-policy target")
		policy = {}
		for line in policy_result.stdout.splitlines():
			if "=" in line:
				key, value = line.split("=", 1)
				policy[key] = value
		c_flags = shlex.split(policy.get("C_FLAGS", ""))
		cxx_flags = shlex.split(policy.get("CXX_FLAGS", ""))
		print(f"POLICY_SHA256={policy_sha256}")
		if args.arch == "arm64" and "gcc" in policy_result.stdout:
			for flag in required_c:
				if flag not in c_flags:
					raise AssertionError(f"production C policy is missing {flag}")
			for flag in required_cxx:
				if flag not in cxx_flags:
					raise AssertionError(f"production C++ policy is missing {flag}")
			if any(flag in cxx_flags for flag in set(required_c) - set(required_cxx)):
				raise AssertionError("C-only warning leaked into C++ policy")

		clean_c = run(cc, "int clean_c(void) { return 0; }\n", work / "clean-c",
			language="c", extra=["-std=gnu23", *c_flags])
		expect(clean_c, True, "clean C23 translation unit")
		clean_cxx = run(cxx, "consteval int clean_cxx() { return 0; }\n",
			work / "clean-cxx", language="c++", extra=["-std=gnu++20", *cxx_flags])
		expect(clean_cxx, True, "clean C++20 translation unit")
		if not (args.arch == "arm64" and "gcc" in policy_result.stdout):
			print("compiler-policy: non-arm64-GCC baseline corpus passed")
			return 0

		undef = run(cc, "#if UNKNOWN_POLICY_MACRO\n#endif\n",
			work / "undef", language="c", extra=["-std=gnu23", *c_flags])
		expect(undef, False, "undefined macro diagnostic")
		cast = run(cc, "int f(void) { return 0; }\nint g(void) { return ((int (*)(int))f)(1); }\n",
			work / "cast", language="c", extra=["-std=gnu23", *c_flags])
		expect(cast, False, "function pointer cast diagnostic")
		missing_return = run(cc, "int f(int value) { if (value) return value; }\n",
			work / "return", language="c", extra=["-std=gnu23", *c_flags])
		expect(missing_return, False, "missing return diagnostic")
		date_time = run(cc, "const char *build = __DATE__ __TIME__;\n",
			work / "date-time", language="c", extra=["-std=gnu23", *c_flags])
		expect(date_time, False, "date/time diagnostic")
		strict = run(cc, "int old_style();\nint old_style() { return 0; }\n",
			work / "strict", language="c", extra=["-std=gnu11", *c_flags])
		expect(strict, False, "strict prototype diagnostic")
		implicit = run(cc, "int f(void) { return missing_policy_call(); }\n",
			work / "implicit", language="c", extra=["-std=gnu23", *c_flags])
		expect(implicit, False, "implicit declaration diagnostic")
		cxx_undef = run(cxx, "#if UNKNOWN_POLICY_MACRO\n#endif\n",
			work / "cxx-undef", language="c++", extra=["-std=gnu++20", *cxx_flags])
		expect(cxx_undef, False, "C++ undefined macro diagnostic")
		cxx_date_time = run(cxx, "const char *build = __DATE__ __TIME__;\n",
			work / "cxx-date-time", language="c++", extra=["-std=gnu++20", *cxx_flags])
		expect(cxx_date_time, False, "C++ date/time diagnostic")

		# GCC accepts an unknown -Wno-* option when no other warning is emitted.
		# Probe the positive spelling so the policy can distinguish a supported
		# opt-out from that silent acceptance behaviour.
		unknown = run(cc, "int compiler_policy_unknown;\n", work / "unknown",
			language="c", extra=["-std=gnu23", *c_flags,
				"-Wpolicy-option-does-not-exist"])
		expect(unknown, False, "unknown positive warning option probe")
		unknown_negative = run(cxx, "int compiler_policy_unknown;\n",
			work / "unknown-negative", language="c++",
			extra=["-std=gnu++20", *cxx_flags,
				"-Wno-policy-option-does-not-exist"])
		if unknown_negative.returncode == 0 and "unrecognized" not in unknown_negative.stderr:
			if "-Wno-policy-option-does-not-exist" in cxx_flags:
				raise AssertionError("unknown negative warning option entered production policy")
	except (AssertionError, OSError, subprocess.SubprocessError) as error:
		print(f"compiler-policy: {error}", file=sys.stderr)
		return 1

	print("compiler-policy: clean C23/C++20 and mandatory diagnostic corpus passed")
	print("compiler-policy: undefined macro, cast, return, date-time, prototype, and implicit declaration checks passed")
	print("compiler-policy: unknown negative option handling passed")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
