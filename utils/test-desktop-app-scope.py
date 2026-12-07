#!/usr/bin/env python3
"""Open and close a mobile application repeatedly through desktop-shell."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import shlex

from test_wait import Wait


spec = spec_from_file_location(
    "desktop", Path(__file__).with_name("test-busmgr-desktop.py")
)
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)


class ScopeDesktop(desktop.Desktop):
    def tap(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {
                "axis": "x", "value": x * 32767 // (self.width - 1)
            }},
            {"type": "abs", "data": {
                "axis": "y", "value": y * 32767 // (self.height - 1)
            }},
            {"type": "btn", "data": {"down": True, "button": "left"}},
        ]})
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}},
        ]})

    def scene_tasks(self):
        output = self.command("busctl --json get /desktop/wm/0 Scene")
        for line in output.splitlines():
            try:
                value = json.loads(line).get("value")
            except (TypeError, json.JSONDecodeError):
                continue
            if isinstance(value, dict) and isinstance(value.get("tasks"), list):
                return value["tasks"]
        raise RuntimeError(f"window manager did not publish tasks: {output!r}")

    def wait_calculator(self, present):
        for wait in Wait(
            f"Calculator {'opens' if present else 'closes'}", timeout=20
        ).poll(self.wait_diagnostics):
            self.check_running()
            matches = [task for task in self.scene_tasks()
                       if task.get("title") == "Calculator"]
            if bool(matches) == present:
                return matches[0] if present else None
            wait.check(self.wait_diagnostics())
        raise AssertionError("unreachable")


def run(build, output, loops):
    guest = None
    try:
        guest = ScopeDesktop(build, output, width=768, height=1024,
                             initrd="test-initramfs.cpio")
        guest.desktop()
        guest.command(
            "busctl --timeout 300000 call /system/config Set "
            + shlex.quote(json.dumps({
                "path": "/desktop/shell/mode", "value": "mobile"
            }))
        )
        guest.desktop()
        for _ in range(loops):
            # Calculator is the first application tile in the mobile launcher.
            guest.tap(199, 148)
            task = guest.wait_calculator(True)
            pid = int(task["pid"])
            guest.command(f"kill -TERM {pid}")
            guest.wait_calculator(False)
        scopes = guest.command(
            "ls -1 /sys/fs/cgroup/esysmgr/sessions 2>/dev/null | wc -l"
        )
        counts = [int(line) for line in scopes.splitlines()
                  if line.strip().isdigit()]
        assert counts and counts[-1] == 0, scopes
        launches = re.findall(r"desktop-shell: launch .* pid \d+$",
                              guest.history, re.MULTILINE)
        assert len(launches) >= loops, (len(launches), loops)
        assert "desktop-shell: app scope" not in guest.history
        assert "desktop-shell: Interrupted system call" not in guest.history
        assert "Device or resource busy" not in guest.history
        assert "No space left on device" not in guest.history
        print(
            f"PASS: {loops} mobile app launches and closes left no session scopes",
            flush=True,
        )
        guest.poweroff()
    finally:
        if guest:
            guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--loops", type=int, default=40)
    args = parser.parse_args()
    if args.loops < 9:
        parser.error("--loops must exceed the per-owner scope quota")
    args.output.mkdir(parents=True, exist_ok=True)
    run(args.build.resolve(), args.output.resolve(), args.loops)


if __name__ == "__main__":
    main()
