#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Publish a second output after the desktop's initial discovery in QEMU."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time
from test_wait import Wait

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


def workarea(guest, output):
    result = guest.command(f"busctl --json get /desktop/wm/{output} Workarea")
    return next(json.loads(line)["value"] for line in result.splitlines() if line.startswith('{"version":'))


def shell_pids(guest):
    result = guest.command("pidof desktop-shell")
    return next(set(line.split()) for line in result.splitlines() if re.fullmatch(r"[0-9]+(?: [0-9]+)*", line))


def output_rows(value):
    if isinstance(value, list):
        return value
    assert isinstance(value, dict), value
    assert value["inventoryGeneration"] > 0, value
    rows = value.get("outputs")
    assert isinstance(rows, list), value
    return rows


def wait_for(observe, ready, description):
    wait = Wait(description)
    while True:
        value = observe()
        if ready(value):
            return value
        wait.check({"observed":value})
        time.sleep(0.1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--multi-output", action="store_true")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        if args.multi_output:
            import os
            os.environ["QEMU_GPU_DEVICES"] = "1"
        qemu_args = ("-device", "virtio-gpu-pci,xres=1024,yres=768") \
            if args.multi_output else ()
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       qemu_args=qemu_args,
                       initrd="test-initramfs.cpio",
                       cmdline="loglevel=6 usb_gadget_functions=adb driver_selftest=window-output-hotplug")
        guest.desktop()
        initial = output_rows(guest.call("/kernel/window", "Outputs"))
        if args.multi_output:
            assert len(initial) >= 2, initial
            keys = {item.get("connectorKey") for item in initial}
            attachments = {item.get("attachment") for item in initial}
            assert len(keys) == len(initial) and None not in keys, initial
            assert len(attachments) == len(initial), initial
            assert all(item.get("role") and item.get("scanout") for item in initial), initial
            print(f"PASS: QEMU virtio-gpu max_outputs=3 published {len(initial)} distinct outputs",
                  flush=True)
            return
        assert len(initial) == 1, initial
        assert {"role", "scanout"} <= initial[0].keys(), initial
        assert initial[0]["scanout"] in ("independent", "mirror", "unknown"), initial
        primary = initial[0]["index"]
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{primary} Screenshot")
        supervisor = session_pid(guest)
        primary_wm = owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot")
        assert primary_wm, "the primary WM has no owner"
        shared = {path: owner_pid(guest, path) for path in
                  ("/desktop/images", "/desktop/notifications")}
        assert all(shared.values()), shared
        first_area = workarea(guest, primary)
        first_shells = shell_pids(guest)
        guest.command("desktop-session-selftest")
        assert "desktop-session selftest: all checks passed" in guest.history
        guest.command("cp /bin/desktopd /tmp/desktopd-real && chmod 755 /tmp/desktopd-real")
        guest.command(f"echo {primary} >/tmp/desktop-output-primary")
        guest.command("rm /bin/desktopd && ln -s /bin/desktop-output-gate /bin/desktopd")
        guest.call("/test/window-output", "Add")
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 2, outputs
        assert all(item.get("role") and item.get("scanout") for item in outputs), outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        expected = {"window-manager", "assistive", "desktop-shell"}
        wait_for(lambda: {entry["name"] for entry in listing(guest, "/test/desktop-output-gate")},
                 lambda names: names == expected,
                 "late children did not reach the gate before opening their output")
        assert owner_pid(guest, f"/desktop/wm/{late}", "Screenshot") is None
        guest.call("/test/window-output", "Remove")
        assert output_rows(guest.call("/kernel/window", "Outputs")) == initial
        wait_for(lambda: listing(guest, "/test/desktop-output-gate"), lambda entries: not entries,
                 "removed output's children were not retired")
        assert session_pid(guest) == supervisor
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm
        assert {path: owner_pid(guest, path) for path in shared} == shared
        guest.command("rm /tmp/desktop-output-primary")
        guest.call("/test/window-output", "Add")
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 2, outputs
        late = next(item["index"] for item in outputs if item["index"] != primary)
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{late} Screenshot")
        assert session_pid(guest) == supervisor, "the supervisor restarted"
        assert owner_pid(guest, f"/desktop/wm/{primary}", "Screenshot") == primary_wm, "the primary WM restarted"
        assert {path: owner_pid(guest, path) for path in shared} == shared, "shared children restarted"
        assert first_shells <= shell_pids(guest), "the first output's shell restarted"
        assert workarea(guest, primary) == first_area, "primary workarea changed during hotplug"
        assert workarea(guest, late), f"late output {late} has no workarea"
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
