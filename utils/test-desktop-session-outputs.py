#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Publish a second output after the desktop's initial discovery in QEMU."""

import argparse
import json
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


def listing(guest, path):
    result = guest.command(f"busctl --json list {path}")
    for line in result.splitlines():
        if line.startswith("[{") or line == "[]":
            return json.loads(line)
    raise RuntimeError(result)


def owner_pid(guest, path, name=None):
    return next((entry["pid"] for entry in listing(guest, path)
                 if entry["kind"] == 2 and (name is None or entry["name"] == name)), None)


def wait_for(check, description):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if check():
            return
        time.sleep(0.1)
    raise TimeoutError(description)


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
        primary_wm = owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot")
        assert primary_wm, "the primary WM has no owner"
        shared = {path: owner_pid(guest, path) for path in
                  ("/desktop/images", "/desktop/notifications")}
        assert all(shared.values()), shared
        first_windows = guest.call(f"/desktop/wm/{primary}", "List", {"system": True})
        assert first_windows, "the first desktop has no windows"
        guest.command("desktop-session-selftest")
        assert "desktop-session selftest: all checks passed" in guest.history
        guest.command("cp /bin/desktopd /tmp/desktopd-real && chmod 755 /tmp/desktopd-real")
        guest.command(f"echo {primary} >/tmp/desktop-output-primary")
        guest.command("rm /bin/desktopd && ln -s /bin/desktop-output-gate /bin/desktopd")
        guest.call("/test/window-output", "Add")
        outputs = guest.call("/kernel/window", "Outputs")
        assert len(outputs) == 2, outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        expected = {"window-manager", "assistive", "desktop-shell"}
        wait_for(lambda: {entry["name"] for entry in listing(guest, "/test/desktop-output-gate")} == expected,
                 "late children did not reach the gate before opening their output")
        assert owner_pid(guest, f"/desktop/wm/{late}", "Screenshot") is None
        guest.call("/test/window-output", "Remove")
        assert guest.call("/kernel/window", "Outputs") == initial
        wait_for(lambda: not listing(guest, "/test/desktop-output-gate"),
                 "removed output's children were not retired")
        assert session_pid(guest) == supervisor
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm
        assert {path: owner_pid(guest, path) for path in shared} == shared
        guest.command("rm /tmp/desktop-output-primary")
        guest.call("/test/window-output", "Add")
        outputs = guest.call("/kernel/window", "Outputs")
        assert len(outputs) == 2, outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        guest.command(f"busctl --timeout 15000 wait /desktop/wm/{late} Screenshot", timeout=20)
        assert session_pid(guest) == supervisor, "the supervisor restarted"
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm, "the primary WM restarted"
        assert {path: owner_pid(guest, path) for path in shared} == shared, "shared children restarted"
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
        guest.command("rm /bin/desktopd && ln -s /kifs/bin/desktopd /bin/desktopd")
        for index in (primary, late):
            guest.command(f"screenshot -w /desktop/wm/{index} /tmp/output-{index}.png")
            guest.command(f"test -s /tmp/output-{index}.png")
        assert "PANIC:" not in guest.history
        print("PASS: remove-before-open and readd preserve primary WM and shared PIDs", flush=True)
    finally:
        if guest.process is not None:
            guest.close()


if __name__ == "__main__":
    main()
