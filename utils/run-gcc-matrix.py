#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run the reproducible GCC toolchain matrix used by branch/candidate jobs."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import sys


ROOT = Path(__file__).resolve().parent.parent
REQUIRED_KEYS = {
	"arch", "version", "package_id", "cross_compile", "cc", "cxx", "ccld",
}
SUPPORTED_ARCHES = {"arm64", "x86_64", "riscv64", "riscv32", "arm"}
VERSION_PATTERN = re.compile(r"(?<![0-9])([0-9]+\.[0-9]+\.[0-9]+)(?![0-9])")
SELFTEST_OFF_CONFIG = "sm8750_defconfig"


def utc() -> str:
	return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def digest(path: Path) -> str:
	hash_object = hashlib.sha256()
	with path.open("rb") as stream:
		for chunk in iter(lambda: stream.read(1024 * 1024), b""):
			hash_object.update(chunk)
	return hash_object.hexdigest()


def command(argv: list[str], *, cwd: Path, env: dict[str, str], log: Path) -> int:
	with log.open("a", encoding="utf-8") as stream:
		stream.write(f"COMMAND={' '.join(argv)}\nUTC={utc()}\n")
		stream.flush()
		process = subprocess.run(argv, cwd=cwd, env=env, stdout=stream,
			stderr=subprocess.STDOUT, check=False)
		stream.write(f"EXIT={process.returncode}\n")
	return process.returncode


def parsed_version(value: str) -> str:
	match = VERSION_PATTERN.search(value)
	if match is None:
		raise ValueError(f"compiler version is not numeric: {value}")
	return match.group(1)


def compiler_identity(command_line: str) -> tuple[str, str, str]:
	argv = shlex.split(command_line)
	if not argv:
		raise ValueError("compiler command is empty")
	version = subprocess.check_output(argv + ["--version"], text=True,
		stderr=subprocess.STDOUT).splitlines()[0]
	target = subprocess.check_output(argv + ["-dumpmachine"], text=True,
		stderr=subprocess.STDOUT).strip()
	return version, target, parsed_version(version)


def validate_toolchains(value: object) -> list[dict[str, str]]:
	if not isinstance(value, list) or not value:
		raise ValueError("toolchains must be a non-empty UTF-8 array")
	result: list[dict[str, str]] = []
	seen: set[tuple[str, str]] = set()
	for item in value:
		if not isinstance(item, dict) or set(item) != REQUIRED_KEYS:
			raise ValueError(f"each toolchain must contain exactly {sorted(REQUIRED_KEYS)}")
		if any(not isinstance(item[key], str) or not item[key]
			for key in REQUIRED_KEYS if key != "cross_compile"):
			raise ValueError("toolchain fields except cross_compile must be non-empty strings")
		parsed_version(item["version"])
		if not isinstance(item["cross_compile"], str):
			raise ValueError("cross_compile must be a string")
		if item["arch"] not in SUPPORTED_ARCHES:
			raise ValueError(f"unsupported toolchain architecture {item['arch']}")
		identity = (item["arch"], item["version"])
		if identity in seen:
			raise ValueError(
				f"duplicate toolchain version {item['version']} for {item['arch']}"
			)
		seen.add(identity)
		for key in ("cross_compile", "cc", "cxx", "ccld"):
			if not Path(item[key]).is_absolute() and key != "cross_compile":
				raise ValueError(f"{key} must be an absolute executable path or command")
		result.append(dict(item))
	return result


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--phase", required=True, choices=("branch", "candidate"))
	parser.add_argument("--toolchains", required=True, type=Path)
	parser.add_argument("--work-dir", required=True, type=Path)
	parser.add_argument("--results-dir", required=True, type=Path)
	args = parser.parse_args()
	jobs = os.environ.get("MATRIX_JOBS", "8")
	if not jobs.isdigit() or int(jobs) < 1 or int(jobs) > 32:
		print("run-gcc-matrix: MATRIX_JOBS must be a decimal value from 1 to 32",
			file=sys.stderr)
		return 2
	cell_jobs = os.environ.get("MATRIX_CELL_JOBS", "1")
	if not cell_jobs.isdigit() or int(cell_jobs) < 1 or int(cell_jobs) > int(jobs):
		print("run-gcc-matrix: MATRIX_CELL_JOBS must be between 1 and MATRIX_JOBS",
			file=sys.stderr)
		return 2
	lto_jobs = os.environ.get("MATRIX_LTO_JOBS", "1")
	if not lto_jobs.isdigit() or int(lto_jobs) < 1:
		print("run-gcc-matrix: MATRIX_LTO_JOBS must be a positive decimal value",
			file=sys.stderr)
		return 2
	cell_budget = int(cell_jobs) + int(lto_jobs)
	if cell_budget > int(jobs):
		print("run-gcc-matrix: cell jobs plus LTO jobs exceed MATRIX_JOBS",
			file=sys.stderr)
		return 2
	try:
		toolchains = validate_toolchains(json.loads(args.toolchains.read_text(encoding="utf-8")))
	except (OSError, ValueError, json.JSONDecodeError) as error:
		print(f"run-gcc-matrix: {error}", file=sys.stderr)
		return 2

	try:
		commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT,
			text=True).strip()
		tree = subprocess.check_output(["git", "rev-parse", "HEAD^{tree}"],
			cwd=ROOT, text=True).strip()
	except (OSError, subprocess.CalledProcessError):
		commit = os.environ.get("MATRIX_COMMIT")
		tree = os.environ.get("MATRIX_TREE")
		if not commit or not tree:
			print("run-gcc-matrix: source is not a git tree and MATRIX_COMMIT/TREE are missing",
				file=sys.stderr)
			return 2
	matrix_test_sha = digest(ROOT / "utils/test-gcc-matrix.py")
	policy_test_sha = digest(ROOT / "utils/test-compiler-policy.py")
	warning_policy_sha = digest(ROOT / "scripts/Makefile.warn")
	args.work_dir.mkdir(parents=True, exist_ok=True)
	args.results_dir.mkdir(parents=True, exist_ok=True)
	ltos = (0,) if args.phase == "branch" else (0, 1)
	cells = [(toolchain, lto) for toolchain in toolchains for lto in ltos]
	max_workers = min(len(cells), max(1, int(jobs) // cell_budget))

	def run_cell(item: tuple[dict[str, str], int]) -> bool:
		toolchain, lto = item
		arch = toolchain["arch"]
		identity: dict[str, str] = {}
		identity_status = "fail"
		try:
			version, target, actual_version = compiler_identity(toolchain["cc"])
			expected_prefix = {
				"arm64": "aarch64-", "x86_64": "x86_64-",
				"riscv64": "riscv64-", "riscv32": "riscv32-",
				"arm": "arm-",
			}[arch]
			if not target.startswith(expected_prefix):
				raise ValueError(
					f"compiler target {target} does not match {arch}")
			expected_version = parsed_version(toolchain["version"])
			if actual_version != expected_version:
				raise ValueError(
					f"compiler version {actual_version} does not match "
					f"configured {toolchain['version']}")
			identity = {"version": version, "parsed_version": actual_version,
				"target": target}
			identity_status = "pass"
		except (OSError, ValueError, subprocess.CalledProcessError) as error:
			identity = {"error": str(error)}
		started = utc()
		cell = args.results_dir / arch / toolchain["version"] / f"lto{lto}"
		o_dir = args.work_dir / arch / toolchain["version"] / f"lto{lto}"
		shutil.rmtree(o_dir, ignore_errors=True)
		cell.mkdir(parents=True, exist_ok=True)
		log = cell / "build.log"
		log.write_text(
			f"HEAD={commit}\nTREE={tree}\nARCH={arch}\nLTO={lto}\n"
			f"MATRIX_JOBS={jobs}\nMATRIX_CELL_JOBS={cell_jobs}\n"
			f"MATRIX_LTO_JOBS={lto_jobs}\n"
			f"MATRIX_CELL_BUDGET={cell_budget}\nMATRIX_MAX_WORKERS={max_workers}\n"
			"MATRIX_CHECK_IDENTITY=1\n"
			f"COMPILER_VERSION={identity.get('version', '')}\n"
			f"COMPILER_TARGET={identity.get('target', '')}\n"
			f"HOST={socket.gethostname()}\nUTC={utc()}\n"
			f"MATRIX_TEST_SHA256={matrix_test_sha}\n"
			f"POLICY_TEST_SHA256={policy_test_sha}\n"
			f"WARNING_POLICY_SHA256={warning_policy_sha}\n",
			encoding="utf-8")
		env = dict(os.environ, ARCH=arch,
			CROSS_COMPILE=toolchain["cross_compile"], CC=toolchain["cc"],
			CXX=toolchain["cxx"], CCLD=toolchain["ccld"], LTO=str(lto),
			TEST_FIXTURES="1", TEST_PROVIDERS="1", LC_ALL="C")
		common = ["make", f"-j{cell_jobs}", f"O={o_dir}", f"ARCH={arch}",
			f"LTO_JOBS={lto_jobs}",
			f"CROSS_COMPILE={toolchain['cross_compile']}",
			f"CC={toolchain['cc']}", f"CXX={toolchain['cxx']}",
			f"CCLD={toolchain['ccld']}", f"LTO={lto}"]
		steps: dict[str, str] = {}
		steps["compiler-identity"] = identity_status
		steps["selftest-off-defconfig"] = "skipped"
		status = 0 if identity_status != "fail" else 1
		if status == 0:
			status = command(common + ["full_defconfig"], cwd=ROOT, env=env, log=log)
		steps["full_defconfig"] = "pass" if status == 0 else "fail"
		if status == 0 and arch == "arm64":
			selftest_off_o = o_dir / "selftest-off"
			selftest_off_common = [
				"make", f"-j{cell_jobs}", f"O={selftest_off_o}",
				f"ARCH={arch}", f"LTO_JOBS={lto_jobs}",
				f"CROSS_COMPILE={toolchain['cross_compile']}",
				f"CC={toolchain['cc']}", f"CXX={toolchain['cxx']}",
				f"CCLD={toolchain['ccld']}", f"LTO={lto}",
			]
			status = command(selftest_off_common + [SELFTEST_OFF_CONFIG],
				cwd=ROOT, env=env, log=log)
			if status == 0:
				status = command(
					selftest_off_common + [str(selftest_off_o / "kernel.thin.elf")],
					cwd=ROOT, env=env, log=log)
			steps["selftest-off-defconfig"] = "pass" if status == 0 else "fail"
		if status == 0:
			status = command(common + ["toolchain-check"], cwd=ROOT,
				env=env, log=log)
			steps["toolchain-check"] = "pass" if status == 0 else "fail"
		else:
			steps["toolchain-check"] = "skipped"
		if status == 0:
			status = command(common + ["all", "test-initramfs-concat.cpio"],
				cwd=ROOT, env=env, log=log)
			steps["all"] = "pass" if status == 0 else "fail"
		else:
			steps["all"] = "skipped"
		policy_log = cell / "diagnostics.log"
		policy_log.write_text(
			f"HEAD={commit}\nTREE={tree}\nARCH={arch}\nLTO={lto}\n"
			f"POLICY_TEST_SHA256={policy_test_sha}\n"
			f"WARNING_POLICY_SHA256={warning_policy_sha}\n",
			encoding="utf-8")
		if status == 0:
			status = command([
				sys.executable, str(ROOT / "utils/test-compiler-policy.py"),
				"--cc", toolchain["cc"], "--cxx", toolchain["cxx"],
				"--ccld", toolchain["ccld"],
				"--cross-compile", toolchain["cross_compile"],
				"--arch", arch, "--work-dir", str(o_dir)],
				cwd=ROOT, env=env, log=policy_log)
			steps["compiler-policy"] = "pass" if status == 0 else "fail"
		else:
			steps["compiler-policy"] = "skipped"
		artifacts: dict[str, str] = {}
		expected_artifacts = [
			o_dir / "kernel.elf", o_dir / "kernel.kern",
			o_dir / "test-initramfs-concat.cpio",
		]
		if arch == "arm64":
			expected_artifacts.append(o_dir / "selftest-off" / "kernel.thin.elf")
		for path in expected_artifacts:
			if path.is_file():
				artifacts[str(path.relative_to(o_dir))] = digest(path)
		missing = [str(path.relative_to(o_dir)) for path in expected_artifacts
			if not path.is_file()]
		if status == 0 and missing:
			status = 1
		if missing:
			steps["artifacts"] = "fail"
		else:
			steps["artifacts"] = "pass"
		result = {
			"commit": commit, "tree": tree, "started_utc": started,
			"host": socket.gethostname(), "arch": arch,
			"package_id": toolchain["package_id"],
			"version": toolchain["version"], "lto": lto,
			"compiler_identity": identity,
			"artifacts": artifacts,
			"tests": {
				"matrix_sha256": matrix_test_sha,
				"policy_sha256": policy_test_sha,
				"warning_policy_sha256": warning_policy_sha,
			},
			"diagnostics": {
				"compiler-policy": steps["compiler-policy"],
				"compiler-identity": identity_status,
				"missing-artifacts": missing,
			},
			"cases": steps,
			"missing_artifacts": missing,
			"status": "pass" if status == 0 else "fail",
		}
		(cell / "result.json").write_text(
			json.dumps(result, indent=2, sort_keys=True) + "\n",
			encoding="utf-8")
		shutil.rmtree(o_dir, ignore_errors=True)
		return status == 0

	with ThreadPoolExecutor(max_workers=max_workers) as executor:
		failed = any(not result for result in executor.map(run_cell, cells))
	return 1 if failed else 0


if __name__ == "__main__":
	raise SystemExit(main())
