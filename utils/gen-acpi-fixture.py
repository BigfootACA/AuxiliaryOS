#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Compile one ASL fixture with the pinned ACPICA iASL into an AML file."""

import argparse
import pathlib
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iasl", type=pathlib.Path, required=True)
    parser.add_argument("--source", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="auxos-acpi-") as temporary:
        prefix = pathlib.Path(temporary) / "fixture"
        subprocess.run(
            [args.iasl, "-p", prefix, "-tc", args.source],
            check=True,
        )
        aml = prefix.with_suffix(".aml").read_bytes()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(aml)


if __name__ == "__main__":
    main()
