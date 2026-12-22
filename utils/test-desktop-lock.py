#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that the delegated desktop's lock screen keeps the focus and input from applications."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def scene(guest):
    for line in guest.command("busctl --json get /desktop/wm/0 Scene").splitlines():
        if line.startswith('{"version":'):
            return json.loads(line)["value"]
    raise RuntimeError("the window manager publishes no Scene")


def until(guest, predicate, what):
    value = None
    for _ in desktop.Wait(what, 60).poll(lambda: {"value": value, **guest.wait_diagnostics()}):
        value = scene(guest)
        if predicate(value):
            return value
        time.sleep(0.2)
    raise RuntimeError(f"{what}: {value!r}")


def press(guest, *codes):
    for code in codes:
        for down in (True, False):
            guest.control("input-send-event", {"events": [
                {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": code}}}]})
        time.sleep(0.3)


def swipe_up(guest):
    def move(y):
        return [{"type": "abs", "data": {"axis": "x", "value": 16384}},
                {"type": "abs", "data": {"axis": "y", "value": y}}]

    guest.control("input-send-event", {"events": move(28000) + [
        {"type": "btn", "data": {"down": True, "button": "left"}}]})
    for y in (22000, 16000, 8192):
        time.sleep(0.1)
        guest.control("input-send-event", {"events": move(y)})
    time.sleep(0.1)
    guest.control("input-send-event", {"events": [
        {"type": "btn", "data": {"down": False, "button": "left"}}]})


def configure(guest, name, value):
    guest.call("/system/config", "Set", {"path": f"/desktop/shell/{name}", "value": value})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop(args.build, args.output, 1024, 768, initrd="test-initramfs.cpio")
    try:
        guest.command("busctl --timeout 300000 wait /system/config Set")
        configure(guest, "mode", "desktop")
        guest.desktop()
        guest.launch("system")
        before = until(guest, lambda value: value["active"] is not None, "an application has the focus")

        configure(guest, "lock_enabled", True)
        configure(guest, "idle_lock_sec", 2)
        until(guest, lambda value: value["locked"], "the lock screen locks the window manager")
        configure(guest, "idle_lock_sec", 60)
        guest.screenshot("locked")

        # A second application asks for the screen the way any does when it starts. Behind the
        # lock it is never presented, so only its build is waited for.
        start = len(guest.history)
        guest.command(f"BUSMGR_TRACE={desktop.TRACE} busmgr --filter=desktop &")
        guest.wait_log("lvgl-app: built Bus Manager", start)
        time.sleep(1)
        guest.clear_trace()
        press(guest, "tab", "down", "ret")
        time.sleep(1)
        value = scene(guest)
        if not value["locked"] or value["active"] is not None or value["tasks"]:
            raise RuntimeError(f"an application got past the lock screen: {value!r}")
        typed = guest.command(f"wc -c < {desktop.TRACE}")
        if not re.search(r"^0\r?$", typed, re.MULTILINE):
            raise RuntimeError(f"keys typed at the lock screen reached an application: {typed!r}")
        guest.screenshot("locked-app")

        swipe_up(guest)
        value = until(guest, lambda value: not value["locked"] and value["active"] is not None,
                      "unlocking returns the focus to an application")
        guest.screenshot("unlocked")
        print(f"PASS the lock screen holds focus and input, before {before['active']}, after {value['active']}",
              flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
