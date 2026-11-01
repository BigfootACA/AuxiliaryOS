#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Publish a second output after the desktop's initial discovery in QEMU."""

import argparse
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def session_pid(guest):
    result = guest.command("pidof desktop-session")
    return next(line for line in result.splitlines() if re.fullmatch(r"[0-9]+", line))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       initrd="test-initramfs.cpio",
                       cmdline="loglevel=6 usb_gadget_functions=adb driver_selftest=window-output-hotplug")
        guest.desktop()
        initial = guest.call("/kernel/window", "Outputs")
        assert len(initial) == 1, initial
        primary = initial[0]["index"]
        guest.command(f"busctl --timeout 10000 wait /desktop/wm/{primary} Screenshot")
        supervisor = session_pid(guest)
        first_windows = guest.call(f"/desktop/wm/{primary}", "List", {"system": True})
        assert first_windows, "the first desktop has no windows"
        guest.command("desktop-session-selftest")
        assert "desktop-session selftest: all checks passed" in guest.history
        guest.call("/test/window-output", "Add")
        outputs = guest.call("/kernel/window", "Outputs")
        assert len(outputs) == 2, outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        guest.command(f"busctl --timeout 15000 wait /desktop/wm/{late} Screenshot", timeout=20)
        assert session_pid(guest) == supervisor, "the supervisor restarted"
        assert {item["pid"] for item in first_windows} <= {
            item["pid"] for item in guest.call(f"/desktop/wm/{primary}", "List", {"system": True})
        }, "the first output's clients restarted"
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if guest.call(f"/desktop/wm/{late}", "List", {"system": True}):
                break
            time.sleep(0.1)
        else:
            raise TimeoutError("the late desktop has no windows")
        for index in (primary, late):
            guest.command(f"screenshot -w /desktop/wm/{index} /tmp/output-{index}.png")
            guest.command(f"test -s /tmp/output-{index}.png")
        assert "PANIC:" not in guest.history
        print("PASS: late output starts its compositor without restarting the session", flush=True)
    finally:
        if guest.process is not None:
            guest.close()


if __name__ == "__main__":
    main()
