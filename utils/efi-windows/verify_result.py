#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate command output written by Windows onto an isolated USB result volume."""

import argparse
from pathlib import Path
import re


def validate_result(contents, case, version, require_optical=False, invocation=None, cpus=None, require_acpi=False):
    if not contents or len(contents) > 64 * 1024:
        raise RuntimeError("invalid result length")
    lines = [line.strip() for line in contents.decode("ascii", errors="replace").splitlines()]
    markers = ["EFI-WINPE-CMD-PASS", case, "EFI-WINPE-COMMAND-END"]
    if invocation is not None:
        markers.append("EFI-COMMAND-RUN-" + invocation)
    if cpus is not None:
        markers.append(f"EFI-WINPE-CPUS-{cpus}")
    if require_acpi:
        markers.append("EFI-ACPI-DUMP-V1")
    for marker in markers:
        if lines.count(marker) != 1:
            raise RuntimeError(f"missing unique guest-written marker: {marker}")
    version = re.escape(version)
    if not any(re.search(r"Microsoft Windows.*(?<![0-9.])" + version + r"(?![0-9.])", line) for line in lines):
        raise RuntimeError("the actual Windows version did not match")
    optical = [line for line in lines if re.fullmatch(r"EFI-OPTICAL-NATIVE-PASS [C-WY-Z]:", line)]
    if require_optical and not optical:
        raise RuntimeError("the original optical boot files were not read by Windows")
    return optical


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result", type=Path, help="EFIRESULT.TXT extracted from the guest-written FAT volume")
    parser.add_argument("--case", required=True, help="Exact EFI-TEST-CASE-* line seeded for this VM")
    parser.add_argument("--version", required=True, help="Expected full Windows version, for example 10.0.19045.3803")
    parser.add_argument("--require-optical", action="store_true", help="Require a complete native read of the original optical boot manager")
    parser.add_argument("--invocation", help="Require this fresh command invocation token")
    parser.add_argument("--cpus", type=int, choices=(1, 4), help="Require the native command processor's logical CPU count")
    parser.add_argument("--acpi-proof", action="store_true", help="Require the fresh ACPI proof marker")
    args = parser.parse_args()
    optical = validate_result(args.result.read_bytes(), args.case, args.version, args.require_optical, args.invocation, args.cpus, args.acpi_proof)
    print(f"PASS: actual Windows {args.version} command output, isolated result volume and unique VM case")
    for line in optical:
        print("PASS: " + line)


if __name__ == "__main__":
    try:
        run()
    except (OSError, RuntimeError) as error:
        raise SystemExit(f"FAIL: {error}; existing VM retained")
