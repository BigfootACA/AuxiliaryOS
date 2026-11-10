#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require a live desktop to finish shutdown without stalling."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--timeout", type=float, default=15,
                        help="maximum seconds without shutdown progress")
    args = parser.parse_args()
    output = Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop(Path(args.build).resolve(), output,
                            initrd="test-initramfs.cpio")
    try:
        guest.desktop()
        start = time.monotonic()
        guest.poweroff(timeout=args.timeout)
        elapsed = time.monotonic() - start
        assert "reboot: console flush returned" in guest.history, guest.history[-4096:]
        print(f"PASS: desktop poweroff exited QEMU in {elapsed:.3f}s", flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
