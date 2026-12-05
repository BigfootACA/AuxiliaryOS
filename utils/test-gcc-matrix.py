#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Regression test for the candidate matrix cell scheduler."""

from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time


ROOT = Path(__file__).resolve().parent.parent
RUNNER_PATH = ROOT / "utils/run-gcc-matrix.py"


def load_runner():
	spec = importlib.util.spec_from_file_location("run_gcc_matrix", RUNNER_PATH)
	assert spec is not None and spec.loader is not None
	module = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(module)
	return module


def main() -> int:
	runner = load_runner()
	test_root = Path(os.environ.get(
		"GCC_MATRIX_TEST_DIR", ROOT / "agents" / ".gcc-matrix-test"
	))
	test_root.mkdir(parents=True, exist_ok=True)
	try:
		expected_commit = subprocess.check_output(
			["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
		expected_tree = subprocess.check_output(
			["git", "rev-parse", "HEAD^{tree}"], cwd=ROOT, text=True).strip()
	except (OSError, subprocess.CalledProcessError):
		expected_commit = os.environ["GCC_MATRIX_EXPECTED_COMMIT"]
		expected_tree = os.environ["GCC_MATRIX_EXPECTED_TREE"]
	with tempfile.TemporaryDirectory(prefix="cell-", dir=test_root) as directory:
		root = Path(directory)
		toolchain_file = root / "toolchains.json"
		work = root / "work"
		results = root / "results"
		fake_bin = root / "bin"
		fake_bin.mkdir()
		host_cc = shutil.which("cc") or "cc"
		compiler_paths = {}
		for arch, target in (("arm64", "aarch64-linux-gnu"),
				("x86_64", "x86_64-linux-gnu"),
				("riscv64", "riscv64-linux-gnu")):
			path = fake_bin / f"{arch}-cc"
			path.write_text(f"#!/bin/sh\nexec {host_cc} \"$@\"\n")
			path.chmod(0o755)
			compiler_paths[arch] = (str(path), target)
		toolchains = [
			{
				"arch": arch, "version": "1.2.3", "package_id": f"{arch}-package",
				"cross_compile": "", "cc": compiler_paths[arch][0],
				"cxx": compiler_paths[arch][0], "ccld": compiler_paths[arch][0],
			}
			for arch in ("arm64", "x86_64", "riscv64")
		]
		toolchain_file.write_text(json.dumps(toolchains), encoding="utf-8")
		fake_make = fake_bin / "make"
		fake_make.write_text("\n".join([
			"#!/bin/sh",
			"set -eu",
			"output=",
			"has_all=0",
			"has_defconfig=0",
			"has_thin_elf=0",
			"policy=0",
			"last=",
			"for argument in \"$@\"; do",
			"        last=$argument",
			"        case $argument in",
			"        O=*) output=${argument#O=} ;;",
			"        all) has_all=1 ;;",
			"        full_defconfig) has_defconfig=1 ;;",
			"        sm8750_defconfig) has_defconfig=1 ;;",
			"        */kernel.thin.elf|kernel.thin.elf) has_thin_elf=1 ;;",
			"        compiler-policy) policy=1 ;;",
			"        esac",
			"done",
			"[ -n \"$output\" ]",
			"mkdir -p \"$output\"",
			"if [ \"$policy\" = 1 ]; then",
			"        printf '%s\\n' 'CC_FAMILY=clang' 'C_FLAGS=-Wundef' 'CXX_FLAGS=-Wundef'",
			"elif [ \"$has_all\" = 1 ]; then",
			"        : >\"$output/kernel.elf\"",
			"        : >\"$output/kernel.kern\"",
			"        : >\"$output/test-initramfs-concat.cpio\"",
			"elif [ \"$has_thin_elf\" = 1 ]; then",
			"        : >\"$output/kernel.thin.elf\"",
			"elif [ \"$has_defconfig\" = 1 ]; then",
			"        mkdir -p \"$output/include/config\"",
			"        : >\"$output/include/config/auto.conf\"",
			"elif [ \"$last\" = toolchain-check ]; then",
			"        printf '%s\\n' 'CC_FAMILY=clang'",
			"fi",
			"" ]))
		fake_make.chmod(0o755)
		fake_git = fake_bin / "git"
		fake_git.write_text("\n".join([
			"#!/bin/sh",
			"set -eu",
			"case \"$1 $2\" in",
			"  'rev-parse HEAD') printf '%s\\n' '" + expected_commit + "' ;;",
			"  'rev-parse HEAD^{tree}') printf '%s\\n' '" + expected_tree + "' ;;",
			"  *) echo 'unexpected git invocation' >&2; exit 2 ;;",
			"esac",
			"" ]))
		fake_git.chmod(0o755)
		real_identity = runner.compiler_identity
		identity_targets = {path: target for path, target in compiler_paths.values()}
		def test_identity(command_line):
			path = command_line.split()[0]
			target = identity_targets[path]
			return "gcc (GCC) 1.2.3", target, "1.2.3"
		runner.compiler_identity = test_identity
		assert runner.parsed_version("gcc (GCC) 16.2.1 20260810") == "16.2.1"
		calls: list[tuple[list[str], Path]] = []
		active = 0
		max_active = 0
		active_lock = threading.Lock()

		real_command = runner.command

		def recording_command(argv, *, cwd, env, log):
			nonlocal active, max_active
			calls.append((list(argv), Path(log)))
			with active_lock:
				active += 1
				max_active = max(max_active, active)
			try:
				time.sleep(0.02)
				return real_command(argv, cwd=cwd, env=env, log=log)
			finally:
				with active_lock:
					active -= 1

		runner.command = recording_command
		old_path = os.environ.get("PATH", "")
		old_jobs = os.environ.get("MATRIX_JOBS")
		old_cell_jobs = os.environ.get("MATRIX_CELL_JOBS")
		old_lto_jobs = os.environ.get("MATRIX_LTO_JOBS")
		os.environ["PATH"] = f"{fake_bin}{os.pathsep}{old_path}"
		os.environ["MATRIX_JOBS"] = "4"
		os.environ["MATRIX_CELL_JOBS"] = "1"
		os.environ["MATRIX_LTO_JOBS"] = "1"
		old_argv = sys.argv
		sys.argv = [
			str(RUNNER_PATH), "--phase", "candidate",
			"--toolchains", str(toolchain_file), "--work-dir", str(work),
			"--results-dir", str(results),
		]
		try:
			status = runner.main()
		finally:
			sys.argv = old_argv
			os.environ["PATH"] = old_path
			if old_jobs is None:
				os.environ.pop("MATRIX_JOBS", None)
			else:
				os.environ["MATRIX_JOBS"] = old_jobs
			if old_cell_jobs is None:
				os.environ.pop("MATRIX_CELL_JOBS", None)
			else:
				os.environ["MATRIX_CELL_JOBS"] = old_cell_jobs
			if old_lto_jobs is None:
				os.environ.pop("MATRIX_LTO_JOBS", None)
			else:
				os.environ["MATRIX_LTO_JOBS"] = old_lto_jobs
		assert status == 0
		assert max_active >= 2
		assert max_active * (1 + 1) <= 4

		expected = {(arch, lto) for arch in ("arm64", "x86_64", "riscv64")
			for lto in (0, 1)}
		seen = set()
		for argv, log in calls:
			if argv and argv[0] == "make" and "full_defconfig" in argv:
				arch = next(value.split("=", 1)[1] for value in argv
					if value.startswith("ARCH="))
				lto = int(next(value.split("=", 1)[1] for value in argv
					if value.startswith("LTO=")))
				seen.add((arch, lto))
				assert "LTO_JOBS=1" in argv
		assert seen == expected
		selftest_calls = [argv for argv, _ in calls if argv and
			"sm8750_defconfig" in argv]
		assert len(selftest_calls) == 2

		for arch, lto in sorted(expected):
			cell = results / arch / "1.2.3" / f"lto{lto}"
			result = json.loads((cell / "result.json").read_text(encoding="utf-8"))
			assert result["arch"] == arch and result["lto"] == lto
			assert result["status"] == "pass"
			assert result["missing_artifacts"] == []
			assert result["tree"]
			assert result["tests"]["matrix_sha256"]
			assert result["tests"]["policy_sha256"]
			assert result["tests"]["warning_policy_sha256"]
			assert result["cases"]["compiler-identity"] == "pass"
			assert set(result["cases"]) == {
				"compiler-identity", "full_defconfig", "selftest-off-defconfig",
				"toolchain-check", "all", "compiler-policy",
				"artifacts",
			}
			assert all(value == "pass" for key, value in result["cases"].items()
				if key not in ("compiler-identity", "selftest-off-defconfig"))
			if arch == "arm64":
				assert result["cases"]["selftest-off-defconfig"] == "pass"
				assert "selftest-off/kernel.thin.elf" in result["artifacts"]
			else:
				assert result["cases"]["selftest-off-defconfig"] == "skipped"
			build_log = (cell / "build.log").read_text(encoding="utf-8")
			assert "HEAD=" in build_log and "TREE=" in build_log
			assert f"ARCH={arch}" in build_log and f"LTO={lto}" in build_log
			assert "MATRIX_TEST_SHA256=" in build_log
			assert "WARNING_POLICY_SHA256=" in build_log
			assert not (work / arch / "1.2.3" / f"lto{lto}").exists()

		policy_calls = [argv for argv, _ in calls if argv and
			str(RUNNER_PATH.parent / "test-compiler-policy.py") in argv]
		assert len(policy_calls) == len(expected)
		for argv in policy_calls:
			assert "--arch" in argv
			assert argv[argv.index("--arch") + 1] in (
				"arm64", "x86_64", "riscv64")
		for arch, lto in expected:
			assert any(
				argv[argv.index("--arch") + 1] == arch and
				argv[argv.index("--work-dir") + 1].endswith(
					f"/{arch}/1.2.3/lto{lto}") and
				f"lto{lto}" in " ".join(argv)
				for argv, _ in calls if argv and any(
					"test-compiler-policy.py" in item for item in argv)
			)
		assert sum(1 for argv, _ in calls if argv and argv[0] == "make" and
			"toolchain-check" in argv) == len(expected)
		assert sum(1 for argv, _ in calls if argv and argv[0] == "make" and
			"all" in argv) == len(expected)

		mismatch_file = root / "mismatch-toolchains.json"
		mismatch_file.write_text(json.dumps([{
			"arch": "arm64", "version": "9.9.9", "package_id": "mismatch",
			"cross_compile": "", "cc": compiler_paths["arm64"][0],
			"cxx": compiler_paths["arm64"][0], "ccld": compiler_paths["arm64"][0],
		}]), encoding="utf-8")
		mismatch_results = root / "mismatch-results"
		sys.argv = [str(RUNNER_PATH), "--phase", "branch",
			"--toolchains", str(mismatch_file), "--work-dir",
			str(root / "mismatch-work"), "--results-dir", str(mismatch_results)]
		assert runner.main() == 1
		mismatch = json.loads((mismatch_results / "arm64" / "9.9.9" /
			"lto0" / "result.json").read_text(encoding="utf-8"))
		assert mismatch["cases"]["compiler-identity"] == "fail"
		assert "does not match configured 9.9.9" in mismatch["compiler_identity"]["error"]
		runner.compiler_identity = real_identity

	print("gcc matrix candidate retained every architecture x LTO cell")
	return 0


if __name__ == "__main__":
	raise SystemExit(main())
