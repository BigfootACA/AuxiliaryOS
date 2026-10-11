#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate the kernel's emitted AML with ACPICA's independent disassembler/compiler."""

import argparse
import pathlib
import re
import subprocess
import zlib


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--iasl", default="iasl")
    args = parser.parse_args()
    lines = args.log.read_bytes().replace(b"\r", b"").splitlines()
    payload = bytearray()
    expected = None
    checksum = None
    for line in lines:
        if match := re.search(rb"AML export begin: (\d+)$", line):
            if expected is not None:
                raise RuntimeError("duplicate AML export")
            expected = int(match[1])
        elif match := re.search(rb"AML export data: ([0-9a-f]+)$", line):
            if expected is None or checksum is not None:
                raise RuntimeError("AML data outside an export")
            payload.extend(bytes.fromhex(match[1].decode()))
        elif match := re.search(rb"AML export end: ([0-9a-f]{8})$", line):
            checksum = int(match[1], 16)
    if expected is None or checksum is None or len(payload) != expected:
        raise RuntimeError("incomplete AML export")
    if zlib.crc32(payload) != checksum or payload[:4] != b"DSDT" or sum(payload) & 255:
        raise RuntimeError("invalid exported DSDT identity/checksum")
    if int.from_bytes(payload[4:8], "little") != len(payload):
        raise RuntimeError("invalid exported DSDT length")
    args.output.mkdir(parents=True, exist_ok=True)
    aml = args.output / "kernel-dsdt.aml"
    aml.write_bytes(payload)
    prefix = args.output / "kernel-dsdt"
    with (args.output / "iasl.log").open("wb") as log:
        subprocess.run([args.iasl, "-d", "-p", str(prefix), str(aml)], stdout=log, stderr=subprocess.STDOUT, check=True)
        subprocess.run(
            [args.iasl, "-tc", "-p", str(args.output / "roundtrip"), str(prefix.with_suffix(".dsl"))],
            stdout=log, stderr=subprocess.STDOUT, check=True,
        )
    print("PASS: ACPICA disassembled and recompiled the kernel's structured DSDT")


if __name__ == "__main__":
    main()
