#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check nested modal ownership and resizing through the real window manager."""

import argparse
import json
from pathlib import Path
import time
from test_wait import Wait

from importlib.util import module_from_spec, spec_from_file_location

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)
WM = "/desktop/wm/0"


def windows(guest):
    return {window["title"]: window for window in guest.call(WM, "List", {"system": True})
            if window["title"].startswith("Dialog probe")}


def wait_chain(guest, count=3, size=None):
    last = None
    for _ in Wait(f"nested dialog chain count={count} size={size}").poll(
            lambda: {"windows": last, **guest.wait_diagnostics()}):
        try:
            last = windows(guest)
        except RuntimeError as error:
            if "TryAgain" not in str(error):
                raise
            time.sleep(0.1)
            continue
        chain = [last.get("Dialog probe " + title) for title in ("owner", "outer", "inner")[:count]]
        if all(chain):
            owner = chain[0]
            geometry = all(all(child[key] == owner[key] for key in ("x", "y", "width", "height"))
                           for child in chain[1:])
            stacked = all(child["z"] > parent["z"] for parent, child in zip(chain, chain[1:]))
            focused = chain[-1]["flags"] & 2
            sized = size is None or (owner["width"], owner["height"]) == size
            if geometry and stacked and focused and sized and len(last) == count:
                return chain
        time.sleep(0.1)


def shell_mode(guest, mode):
    guest.command("busctl --timeout 300000 call /system/config Set " + desktop.shlex.quote(json.dumps(
        {"path": "/desktop/shell/mode", "value": mode})))
    owner = None
    for _ in Wait(f"dialog owner geometry matches {mode}").poll(
            lambda: {"owner": owner, **guest.wait_diagnostics()}):
        try:
            owner = windows(guest).get("Dialog probe owner")
        except RuntimeError as error:
            if "TryAgain" not in str(error):
                raise
            continue
        if owner is None or (owner["width"] == guest.width) == (mode == "mobile"):
            return
        time.sleep(0.1)


def run(build, output, mobile):
    output.mkdir()
    guest = desktop.Desktop(build, output, width=480 if mobile else 1024,
                            height=800 if mobile else 768, initrd="test-initramfs.cpio")
    try:
        guest.desktop()
        shell_mode(guest, "mobile" if mobile else "desktop")
        guest.command("gui-lvgl-selftest --desktop-probe >/tmp/dialog-probe.log 2>&1 & "
                      "echo $! >/tmp/dialog-probe.pid")
        chain = wait_chain(guest)
        guest.screenshot("nested")
        owner = chain[0]["id"]
        guest.call(WM, "Activate", {"id": owner})
        chain = wait_chain(guest)
        assert chain[0]["z"] < chain[1]["z"] < chain[2]["z"], chain
        assert chain[2]["flags"] & 2, chain
        if mobile:
            shell_mode(guest, "desktop")
        guest.command("kill -USR1 $(cat /tmp/dialog-probe.pid)")
        wait_chain(guest, size=(min(600, guest.width - 4), 360))
        guest.screenshot("landscape-parent")
        guest.command("kill -USR1 $(cat /tmp/dialog-probe.pid)")
        wait_chain(guest, size=(420, 500))
        guest.screenshot("portrait-parent")
        if mobile:
            shell_mode(guest, "mobile")
            chain = wait_chain(guest)
            assert chain[0]["width"] == 480, chain
            guest.screenshot("mobile-reflow")
        for count in (2, 1):
            guest.call(WM, "InjectKey", {"code": 1, "pressed": True})
            guest.call(WM, "InjectKey", {"code": 1, "pressed": False})
            wait_chain(guest, count=count)
        guest.command("kill $(cat /tmp/dialog-probe.pid)")
        guest.poweroff()
        print(f"PASS: {'mobile' if mobile else 'desktop'} nested focus, stacking, resize and Escape", flush=True)
    finally:
        guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    output = Path(args.output).resolve()
    output.mkdir(parents=True, exist_ok=True)
    for mobile in (False, True):
        run(Path(args.build).resolve(), output / ("mobile" if mobile else "desktop"), mobile)


if __name__ == "__main__":
    main()
