#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure CPU ticks in a settled QEMU desktop session."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import shlex
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)

STAT = re.compile(r"^(\d+) \((.*)\) ([A-Za-z] .+)$")


class IdleDesktop(desktop.Desktop):
    def wait_netd_running(self, condition):
        for _ in desktop.Wait(condition).poll(self.wait_diagnostics):
            status = self.command("esysctl status netd")
            main_pid = re.search(r"main-pid:\s*(\d+)", status)
            if "status: running" in status and main_pid:
                # netd is an applet in the nettools binary; esysmgr's main PID
                # is the stable identity to track in /proc snapshots.
                self.netd_pid = int(main_pid.group(1))
                return
            self.command("true")
        raise RuntimeError("netd did not report a running main PID")

    def show_desktop(self, mode):
        self.command("busctl --timeout 300000 wait /system/config Set")
        self.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        self.desktop()

    def launch_mobile_app(self):
        # The dock occupies the first four applications; Calculator is the
        # second application-grid tile on the 768x1024 mobile layout. Tap its
        # production LVGL button, which calls shell_start_app().
        self.click(199, 148)
        for _ in desktop.Wait("mobile shell launches Calculator", 12).poll(self.wait_diagnostics):
            scene = self.command("busctl --json get /desktop/wm/0 Scene")
            for line in scene.splitlines():
                if line.startswith('{"version":') and any(
                        task["title"] == "Calculator" for task in json.loads(line)["value"]["tasks"]):
                    for task in json.loads(line)["value"]["tasks"]:
                        if task["title"] == "Calculator":
                            self.calculator_pid = task["pid"]
                    return
            time.sleep(0.2)

    def assert_active_scope(self):
        if not getattr(self, "calculator_pid", None):
            return
        output = self.command("cat /proc/%d/cgroup" % self.calculator_pid)
        groups = [line.split("::", 1)[1].strip() for line in output.splitlines()
                  if "::/system/desktop-session/0/apps/" in line]
        if not groups:
            raise RuntimeError(
                f"Calculator pid {self.calculator_pid} is not in an esysmgr session scope: {output!r}"
            )
        print(f"PASS Calculator pid {self.calculator_pid} in {groups[-1]}", flush=True)

    def clock_pixels(self):
        ppm = self.screenshot("panel").read_bytes()
        header = re.match(rb"P6\s+\d+\s+\d+\s+255\s", ppm)
        pixels = ppm[header.end():]
        stride = self.width * 3
        return b"".join(pixels[y * stride + (self.width - 220) * 3:
                               y * stride + (self.width - 48) * 3] for y in range(32))

    def wait_shell_started(self, old):
        # The desktop needs confd and restarts with it: a new shell has to finish starting.
        previous = None
        for _ in desktop.Wait("the restarted shell settles", 60).poll(self.wait_diagnostics):
            time.sleep(1)
            try:
                tasks = self.snapshot()
            except RuntimeError as error:
                if "is missing from guest procfs" not in str(error):
                    raise
                continue
            shell = {key: ticks for key, ticks in tasks.items()
                     if key[1] == "desktop-shell" and key not in old}
            if shell and shell == previous:
                return
            previous = shell

    def check_wifi_update(self):
        old = self.snapshot().keys()
        self.command("esysctl restart confd")
        self.command("esysctl restart netd")
        self.wait_netd_running("netd restarts before idle recovery checks")
        self.wait_shell_started(old)
        before = self.snapshot()
        time.sleep(2)
        after = self.snapshot()
        for key in before.keys() & after.keys():
            pid, name, _ = key
            if name == "desktop-shell" and after[key] - before[key] > 10:
                raise RuntimeError("desktop-shell spins after service watch recovery")
        print("PASS desktop service watches recover after owner restart", flush=True)
        self.wait_between_clock_updates()
        before = self.clock_pixels()
        self.command("esysctl stop netd")
        for _ in desktop.Wait("netd stops for the radio fixture").poll(
                self.wait_diagnostics):
            if "status: stopped (success)" in self.command(
                    "esysctl status netd"):
                break
            self.command("true")
        mock_pid = 0
        try:
            output = self.command(
                "desktop-shell-network-selftest mock-radio & echo $!")
            pids = [line.strip() for line in output.splitlines()
                    if line.strip().isdecimal()]
            if not pids:
                raise RuntimeError(f"mock radio did not start: {output!r}")
            mock_pid = int(pids[-1])
            self.wait_log("desktop-shell mock radio: ready")
            state = self.command(
                "busctl --json get /system/network/Wifi/idle-test State")
            assert '"authorized":true' in state, state
            for _ in desktop.Wait("Wi-Fi glyph follows association", 5).poll(
                    self.wait_diagnostics):
                if self.clock_pixels() != before:
                    print("PASS desktop clock updated on Wi-Fi association", flush=True)
                    return
                time.sleep(0.1)
        finally:
            if mock_pid:
                self.command(f"kill {mock_pid} 2>/dev/null || true")
            self.command("esysctl start netd")
            self.wait_netd_running("netd restarts after the radio fixture")

    def wallpaper_state(self):
        output = self.command("busctl --json get /desktop/wallpaper State")
        for line in output.splitlines():
            try:
                value = json.loads(line).get("value")
            except (TypeError, json.JSONDecodeError):
                continue
            if isinstance(value, dict) and isinstance(value.get("id"), str):
                return value
        raise RuntimeError(f"wallpaper state was not a map: {output!r}")

    def wait_wallpaper_state(self):
        for _ in desktop.Wait("wallpaper service state").poll(self.wait_diagnostics):
            try:
                return self.wallpaper_state()
            except RuntimeError:
                time.sleep(0.1)
        raise RuntimeError("wallpaper service did not publish State")

    def set_wallpaper(self, preset):
        state = self.wait_wallpaper_state()
        request = json.dumps(
            {"expected_id": state["id"], "preset": preset},
            separators=(",", ":"),
        )
        self.command(
            "busctl --json call /desktop/wallpaper SetPreset "
            + shlex.quote(request)
        )

    def check_wallpaper_idle(self):
        self.command("esysctl restart wallpaperd")
        self.wait_wallpaper_state()
        try:
            self.set_wallpaper("live")
            time.sleep(1)
            self.set_wallpaper("aurora")
            time.sleep(3)
            before = self.snapshot()
            time.sleep(3)
            after = self.snapshot()
            shell_ticks = [
                after[key] - before[key]
                for key in before.keys() & after.keys()
                if key[1] == "desktop-shell"
            ]
            if not shell_ticks or any(ticks != 0 for ticks in shell_ticks):
                raise RuntimeError(
                    f"desktop-shell ticks after live-to-static transition: {shell_ticks}"
                )
            print("PASS live-to-static wallpaper transition reaches idle", flush=True)
        finally:
            self.set_wallpaper("aurora")

    def check_idle_wakeups(self):
        before = self.snapshot()
        time.sleep(5)
        after = self.snapshot()
        for name in ("desktop-shell", "netd"):
            ticks = [
                after[key] - before[key]
                for key in before.keys() & after.keys()
                if key[1] == name
            ]
            if not ticks or any(ticks):
                raise RuntimeError(f"{name} woke while idle: {ticks}")
        print("PASS desktop-shell and netd stay asleep while idle", flush=True)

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
            numeric_pid = int(pid)
            if numeric_pid == getattr(self, "netd_pid", None):
                name = "netd"
            tasks[(numeric_pid, name, int(fields[19]))] = int(fields[11]) + int(fields[12])
        names = {name for _, name, _ in tasks}
        for name in ("desktop-shell", "window-manager", "esysmgr"):
            if name not in names:
                raise RuntimeError(f"{name} is missing from guest procfs")
        if not any(name.startswith("kworker/") for name in names):
            raise RuntimeError("no kernel workers in guest procfs")
        self.assert_active_scope()
        return tasks


    def wait_between_clock_updates(self):
        # The clock has one real deadline per minute. Measure between them.
        result = self.command("date +%s")
        lines = [line for line in result.splitlines() if line.isdecimal()]
        if len(lines) != 1:
            raise RuntimeError(f"cannot read guest clock: {result!r}")
        second = int(lines[0]) % 60
        # Leave enough room for the 30-second sample and its two snapshots.
        if second < 3 or second > 15:
            time.sleep((3 - second) % 60)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--task", action="append", nargs="+",
                        help="check these task names (repeatable)")
    parser.add_argument("--mode", choices=("desktop", "mobile", "handheld"),
                        action="append", help="boot this shell mode (repeatable)")
    parser.add_argument("--exercise-shell", action="store_true")
    parser.add_argument("--exercise-recovery", action="store_true")
    args = parser.parse_args()
    args.task = [name for group in (args.task or []) for name in group]
    failed = False
    for mode in args.mode or ["desktop"]:
        failed = measure(args, mode) or failed
    return failed


def measure(args, mode):
    width, height = (768, 1024) if mode == "mobile" else (1024, 768)
    guest = IdleDesktop(args.build, args.output / mode, width, height, initrd="test-initramfs.cpio")
    try:
        guest.show_desktop(mode)
        guest.netd_pid = None
        guest.command("esysctl start netd")
        guest.wait_netd_running("netd starts for idle sampling")
        if args.exercise_shell and mode == "mobile":
            guest.launch_mobile_app()
        time.sleep(15)
        guest.wait_between_clock_updates()
        # Let the shell consume a deadline that was already due at the boundary.
        time.sleep(1)
        time.sleep(2)
        # Complete the settling interval before taking the baseline.  The
        # shell may handle a one-off bus request while the guest is settling.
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
            print(f"{'OK' if ticks == 0 else 'FAIL'} {name} [{pid}]: {ticks:+d} ticks")
            failures += ticks != 0
        for pid, name, _ in sorted(before.keys() ^ after.keys()):
            if args.task and name not in args.task:
                continue
            print(f"FAIL {name} [{pid}]: task appeared or exited while idle")
            failures += 1
        print(f"desktop idle ({mode}): {len(selected)} tasks checked, {failures} failures", flush=True)
        if args.exercise_recovery and mode == "desktop":
            guest.check_wifi_update()
            guest.check_wallpaper_idle()
            guest.check_idle_wakeups()
        return bool(failures)
    finally:
        guest.close()


if __name__ == "__main__":
    raise SystemExit(main())
