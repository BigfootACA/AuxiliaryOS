#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure CPU ticks in a settled QEMU desktop session."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)

STAT = re.compile(r"^(\d+) \((.*)\) ([A-Za-z] .+)$")


class IdleDesktop(desktop.Desktop):
    def show_desktop(self, mode):
        self.command("busctl --timeout 300000 wait /system/config Set")
        self.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        self.desktop()

    def launch_mobile_app(self):
        self.screenshot("mobile-home")
        # Calculator is the third tile in the 768x1024 home screen.
        self.click(321, 136)
        for _ in desktop.Wait("mobile shell launches Calculator", 12).poll(self.wait_diagnostics):
            scene = self.command("busctl --json get /desktop/wm/0 Scene")
            for line in scene.splitlines():
                if line.startswith('{"version":') and any(
                        task["title"] == "Calculator" for task in json.loads(line)["value"]["tasks"]):
                    return
            time.sleep(0.2)

    def clock_pixels(self):
        ppm = self.screenshot("panel").read_bytes()
        header = re.match(rb"P6\s+\d+\s+\d+\s+255\s", ppm)
        pixels = ppm[header.end():]
        stride = self.width * 3
        return b"".join(pixels[y * stride + (self.width - 220) * 3:
                               y * stride + (self.width - 48) * 3] for y in range(32))

    def check_wifi_update(self):
        self.wait_between_clock_updates()
        before = self.clock_pixels()
        self.command("desktop-shell-network-selftest mock-radio &")
        self.wait_log("desktop-shell mock radio: ready")
        state = self.command("busctl --json get /system/network/Wifi/idle-test State")
        assert '"authorized":true' in state, state
        for _ in desktop.Wait("Wi-Fi glyph follows association", 5).poll(self.wait_diagnostics):
            if self.clock_pixels() != before:
                print("PASS desktop clock updated on Wi-Fi association", flush=True)
                return
            time.sleep(0.1)

    def snapshot(self):
        output = self.command(
            'echo "IDLE_SAMPLER $$"; set --; '
            'for pid in $(ls -1 /proc); do '
            'case "$pid" in *[!0-9]*|"") ;; '
            '*) set -- "$@" "/proc/$pid/stat";; esac; done; '
            'cat "$@" 2>/dev/null || true',
            timeout=60,
        )
        sampler = re.search(r"^IDLE_SAMPLER (\d+)\r?$", output, re.MULTILINE)
        if sampler is None:
            raise RuntimeError("guest did not report its sampler PID")
        tasks = {}
        for line in output.splitlines():
            match = STAT.fullmatch(line)
            if match is None:
                continue
            pid, name, tail = match.groups()
            if pid == sampler[1]:
                continue
            fields = tail.split()  # field 3 (state) is at index 0
            tasks[(int(pid), name, int(fields[19]))] = int(fields[11]) + int(fields[12])
        names = {name for _, name, _ in tasks}
        for name in ("desktop-shell", "window-manager", "esysmgr"):
            if name not in names:
                raise RuntimeError(f"{name} is missing from guest procfs")
        if not any(name.startswith("kworker/") for name in names):
            raise RuntimeError("no kernel workers in guest procfs")
        return tasks


    def wait_between_clock_updates(self):
        # The clock has one real deadline per minute. Measure between them.
        result = self.command("date +%s")
        lines = [line for line in result.splitlines() if line.isdecimal()]
        if len(lines) != 1:
            raise RuntimeError(f"cannot read guest clock: {result!r}")
        second = int(lines[0]) % 60
        if second < 3 or second > 23:
            time.sleep((3 - second) % 60)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--task", action="append", help="check this task name (repeatable)")
    parser.add_argument("--mode", choices=("desktop", "mobile", "handheld"),
                        action="append", help="boot this shell mode (repeatable)")
    parser.add_argument("--exercise-shell", action="store_true")
    args = parser.parse_args()
    failed = False
    for mode in args.mode or ["desktop"]:
        failed = measure(args, mode) or failed
    return failed


def measure(args, mode):
    width, height = (768, 1024) if mode == "mobile" else (1024, 768)
    guest = IdleDesktop(args.build, args.output / mode, width, height, initrd="test-initramfs.cpio")
    try:
        guest.show_desktop(mode)
        if args.exercise_shell and mode == "mobile":
            guest.launch_mobile_app()
        time.sleep(15)
        guest.wait_between_clock_updates()
        before = guest.snapshot()
        start = time.monotonic()
        time.sleep(30)
        after = guest.snapshot()
        elapsed = time.monotonic() - start
        failures = 0
        common = before.keys() & after.keys()
        selected = {key for key in common if not args.task or key[1] in args.task}
        missing = set(args.task or ()) - {key[1] for key in selected}
        if missing:
            raise RuntimeError(f"no stable task matching {sorted(missing)!r}")
        print(f"Measured {len(before)} tasks in {mode} over {elapsed:.2f} s (100 ticks/s)")
        for key in sorted(selected, key=lambda key: (before[key] - after[key], key)):
            ticks = after[key] - before[key]
            pid, name, _ = key
            print(f"{'FAIL' if ticks else 'OK'} {name} [{pid}]: {ticks:+d} ticks")
            failures += bool(ticks)
        for pid, name, _ in sorted(before.keys() ^ after.keys()):
            if args.task and name not in args.task:
                continue
            print(f"FAIL {name} [{pid}]: task appeared or exited while idle")
            failures += 1
        print(f"desktop idle ({mode}): {len(selected)} tasks checked, {failures} failures", flush=True)
        if args.exercise_shell and mode == "desktop":
            guest.check_wifi_update()
        return bool(failures)
    finally:
        guest.close()


if __name__ == "__main__":
    raise SystemExit(main())
