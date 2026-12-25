#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Turn a running desktop's output through its confd setting in QEMU and back."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import time
from test_wait import Wait

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


def owner_pid(guest, path, name):
    result = guest.command(f"busctl --json list {path}")
    for line in result.splitlines():
        if line.startswith("[{"):
            try:
                entries = json.loads(line)
            except json.JSONDecodeError:
                # A kernel message cut into the listing: let the caller read it again.
                return None
            return next((entry["pid"] for entry in entries
                         if entry["kind"] == 2 and entry["name"] == name), None)
    return None


def wait_for(observe, ready, description, timeout=300):
    wait = Wait(description, timeout)
    while True:
        value = observe()
        if ready(value):
            return value
        wait.check({"observed": value})
        time.sleep(0.1)


def output_rows(value):
    if not isinstance(value, dict) or not isinstance(value.get("outputs"), list):
        raise AssertionError(f"unexpected output inventory: {value!r}")
    return value["outputs"]


def desktop_shown(guest):
    output = guest.command("busctl --json get /desktop/session DesktopShown")
    for line in output.splitlines():
        if line.startswith('{"version":'):
            return json.loads(line).get("value") == 1
    return False


def generation(guest, index):
    outputs = output_rows(guest.call("/kernel/window", "Outputs"))
    return next(item["generation"] for item in outputs if item["index"] == index)


def caps(guest, index):
    return guest.call(f"/kernel/window/{index}", "Caps")


def windows(guest, index):
    try:
        output = guest.command(f"busctl --json get /desktop/wm/{index} Scene")
    except RuntimeError as error:
        if "busctl: Scene: nothing by that name" in str(error):
            return None
        raise
    for line in output.splitlines():
        if line.startswith('{"version":'):
            scene = json.loads(line).get("value")
            if not isinstance(scene, dict):
                return None
            return [task for task in scene.get("tasks", [])
                    if task.get("visible") and not task.get("minimized")]
    raise RuntimeError(output)


def told_rotations(guest, index):
    """The rotation each window of the output has in its published configuration."""
    base = f"/desktop/wm/{index}/windows"
    told = []
    try:
        listing = guest.command(f"busctl --json list {base}")
        entries = next(json.loads(line) for line in listing.splitlines() if line.startswith("[{"))
        for path in sorted({entry["path"] for entry in entries if entry["name"] == "Configuration"}):
            output = guest.command(f"busctl --json get {path} Configuration")
            told.append(next(json.loads(line)["value"]["rotation"] for line in output.splitlines()
                             if line.startswith('{"version":')))
    except (RuntimeError, StopIteration, json.JSONDecodeError):
        # No window yet, one that went meanwhile, or a kernel message cut into the answer.
        return []
    return told


def told(guest, index, degrees):
    wait_for(lambda: told_rotations(guest, index),
             lambda values: values and all(value == degrees for value in values),
             f"the windows of output {index} are told of {degrees} degrees", timeout=30)
    print(f"PASS: the windows are told the output is turned by {degrees}", flush=True)


def turn(guest, key, degrees, index, before_generation, before_wm, manager=False):
    if manager:
        guest.call(f"/desktop/wm/{index}", "SetRotation", {"rotation": degrees})
    elif degrees is None:
        guest.call("/system/config", "Delete", {"path": key})
    else:
        guest.call("/system/config", "Set", {"path": key, "value": degrees})
    wait_for(lambda: generation(guest, index), lambda value: value != before_generation,
             f"output {index} generation advances after the rotation setting {degrees}")
    wm = wait_for(lambda: owner_pid(guest, f"/desktop/wm/{index}", "Screenshot"),
                  lambda pid: pid and pid != before_wm,
                  f"output {index} window manager restarts for rotation {degrees}")
    return generation(guest, index), wm


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop.__new__(desktop.Desktop)
    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       initrd="test-initramfs.cpio", cmdline="loglevel=4 usb_gadget_functions=adb")
        guest.desktop()
        outputs = output_rows(guest.call("/kernel/window", "Outputs"))
        assert len(outputs) == 1, outputs
        index = outputs[0]["index"]
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{index} Screenshot")
        displays = guest.call("/kernel/display", "Outputs")
        assert len(displays) == 1 and displays[0].get("device"), displays
        key = "/display/rotation/" + displays[0]["device"].replace("/", "-")
        upright = caps(guest, index)
        assert (upright["width"], upright["height"], upright.get("rotation", 0)) == (1024, 768, 0), upright
        print("PASS: the upright output reports 1024x768", flush=True)

        wm = wait_for(lambda: owner_pid(guest, f"/desktop/wm/{index}", "Screenshot"), bool,
                      "the window manager has an owner")
        gen, wm = turn(guest, key, 90, index, generation(guest, index), wm)
        guest.desktop()
        turned = caps(guest, index)
        assert (turned["width"], turned["height"], turned["rotation"]) == (768, 1024, 90), turned
        print("PASS: a rotation setting of 90 lays the output out at 768x1024", flush=True)
        wait_for(lambda: desktop_shown(guest), bool,
                 "the turned desktop session is shown again", timeout=30)
        told(guest, index, 90)
        guest.command(f"screenshot -w /desktop/wm/{index} /tmp/turned.png")
        guest.command("test -s /tmp/turned.png")
        gen, wm = turn(guest, key, None, index, gen, wm)
        guest.desktop()
        back = caps(guest, index)
        assert (back["width"], back["height"], back["rotation"]) == (1024, 768, 0), back
        print("PASS: deleting the setting returns the output to 1024x768", flush=True)
        wait_for(lambda: desktop_shown(guest), bool,
                 "the upright desktop session is shown again", timeout=30)
        gen, wm = turn(guest, key, 180, index, generation(guest, index), wm)
        guest.desktop()
        half = caps(guest, index)
        assert (half["width"], half["height"], half["rotation"]) == (1024, 768, 180), half
        print("PASS: a half turn lays the output out again at the same size", flush=True)
        wait_for(lambda: desktop_shown(guest), bool,
                 "the half turned desktop session is shown again", timeout=30)
        told(guest, index, 180)
        guest.command(f"busctl --timeout 300000 wait /desktop/wm/{index} SetRotation")
        gen, wm = turn(guest, key, 270, index, generation(guest, index), wm, manager=True)
        guest.desktop()
        asked = caps(guest, index)
        assert (asked["width"], asked["height"], asked["rotation"]) == (768, 1024, 270), asked
        print("PASS: the window manager's SetRotation turns the output itself", flush=True)
        wait_for(lambda: desktop_shown(guest), bool,
                 "the desktop session is shown again after SetRotation", timeout=30)
        assert "PANIC:" not in guest.history
    finally:
        if guest.process is not None:
            guest.close()


if __name__ == "__main__":
    main()
