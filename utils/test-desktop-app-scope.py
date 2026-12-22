#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Open and close a mobile application repeatedly through desktop-shell."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import shlex
import time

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

    def swipe(self, x1, y1, x2, y2, steps=8):
        def point(x, y):
            return {"type": "abs", "data": {
                "axis": "x", "value": x * 32767 // (self.width - 1)
            }}, {"type": "abs", "data": {
                "axis": "y", "value": y * 32767 // (self.height - 1)
            }}
        events = list(point(x1, y1)) + [
            {"type": "btn", "data": {"down": True, "button": "left"}}
        ]
        self.control("input-send-event", {"events": events})
        for step in range(1, steps + 1):
            x = x1 + (x2 - x1) * step // steps
            y = y1 + (y2 - y1) * step // steps
            self.control("input-send-event", {"events": list(point(x, y))})
            time.sleep(0.03)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}
        ]})

    def scene(self):
        output = self.command("busctl --json get /desktop/wm/0 Scene")
        for line in output.splitlines():
            try:
                value = json.loads(line).get("value")
            except (TypeError, json.JSONDecodeError):
                continue
            if isinstance(value, dict) and isinstance(value.get("tasks"), list):
                return value
        raise RuntimeError(f"window manager did not publish tasks: {output!r}")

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
        try:
            for wait in Wait(
                f"Calculator {'opens' if present else 'closes'}", timeout=20
            ).poll(self.wait_diagnostics):
                self.check_running()
                matches = [task for task in self.scene_tasks()
                           if task.get("title") == "Calculator"]
                if bool(matches) == present:
                    return matches[0] if present else None
                wait.check(self.wait_diagnostics())
        except TimeoutError:
            print(self.command(
                "logctl -j -u desktop-session 2>/dev/null || true"
            ), flush=True)
            raise
        raise AssertionError("unreachable")

    def fixture_pids(self):
        output = self.command(
            "cat /tmp/desktop-app-scope-pids 2>/dev/null || true"
        )
        return [int(line) for line in output.splitlines()
                if line.strip().isdigit()]

    def wait_fixture_launch(self, number):
        for wait in Wait(
            f"detached scope fixture launch {number}", timeout=20
        ).poll(self.wait_diagnostics):
            self.check_running()
            logs = self.command(
                "logctl -j -u desktop-session 2>/dev/null || true"
            ) + self.history
            launched = list(dict.fromkeys(re.findall(
                r"desktop-shell: launch /kifs/bin/sshd-session-test pid (\d+)",
                logs,
            )))
            pids = self.fixture_pids()
            if len(launched) >= number and len(pids) >= number:
                leader = int(launched[number - 1])
                descendant = pids[number - 1]
                scope = self.assert_fixture_scope(descendant)
                return leader, descendant, scope
            if len(launched) >= number:
                leader = int(launched[number - 1])
                if re.search(
                    rf"desktop-shell: pid {leader} exited with status [1-9]\d*",
                    logs,
                ):
                    raise AssertionError(
                        f"scope fixture leader {leader} exited before handshake"
                    )
            try:
                wait.check({
                    **self.wait_diagnostics(),
                    "launches": len(launched),
                    "fixture_pids": len(pids),
                })
            except TimeoutError:
                print(self.command(
                    "cat /tmp/desktop-app-scope-pids 2>/dev/null || true"
                ), flush=True)
                print(self.command(
                    "logctl -j -u desktop-session 2>/dev/null || true"
                ), flush=True)
                raise
        raise AssertionError("unreachable")

    def wait_foreground_pid(self, pid):
        for wait in Wait("app remains visible after launch timeout",
                         timeout=20).poll(self.wait_diagnostics):
            self.check_running()
            scene = self.scene()
            for task in scene["tasks"]:
                if task.get("pid") == pid and task.get("visible"):
                    return
            wait.check({**self.wait_diagnostics(), "scene": scene})
        raise AssertionError("unreachable")

    def wait_visible_task(self):
        for wait in Wait("app task remains visible after launch timeout",
                         timeout=20).poll(self.wait_diagnostics):
            self.check_running()
            tasks = self.scene()["tasks"]
            if any(task.get("visible") for task in tasks):
                return
            wait.check({**self.wait_diagnostics(), "tasks": tasks})
        raise AssertionError("unreachable")

    def stop_early(self, name):
        output = self.command(
            f"while ! pidof {name} >/dev/null; do sleep 0.01; done; pidof {name}"
        )
        pids = [int(value) for value in output.split() if value.isdigit()]
        if not pids:
            raise AssertionError(f"{name} did not start: {output!r}")
        self.command(f"kill -STOP {pids[0]}")
        return pids[0]

    def wait_task_pid(self, title):
        for wait in Wait(f"{title} window appears", timeout=20).poll(
                self.wait_diagnostics):
            self.check_running()
            for task in self.scene()["tasks"]:
                if task.get("title") == title:
                    return task["pid"]
            wait.check(self.wait_diagnostics())
        raise AssertionError("unreachable")

    def wait_visible_title(self, title):
        for wait in Wait(f"{title} window becomes visible", timeout=20).poll(
                self.wait_diagnostics):
            self.check_running()
            if any(task.get("title") == title and task.get("visible")
                   for task in self.scene()["tasks"]):
                return
            wait.check(self.wait_diagnostics())
        raise AssertionError("unreachable")

    def assert_fixture_scope(self, pid):
        output = self.command(
            f"cat /proc/{pid}/cgroup 2>/dev/null || true"
        )
        match = re.search(
            r"(?m)^0::/system/desktop-session/0/apps/([0-9]+)\s*$", output
        )
        if not match:
            raise AssertionError(
                f"detached fixture {pid} escaped its app scope: {output!r}"
            )
        return match.group(1)

    def tap_fixture(self):
        # The fixture follows the eight pinned apps and the first eight
        # alphabetic entries, placing it at the first tile of the third row.
        self.tap(77, 340)

    def tap_fixture_raw(self):
        x, y = 77, 340
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {
                "axis": "x", "value": x * 32767 // (self.width - 1)
            }},
            {"type": "abs", "data": {
                "axis": "y", "value": y * 32767 // (self.height - 1)
            }},
            {"type": "btn", "data": {"down": True, "button": "left"}},
            {"type": "btn", "data": {"down": False, "button": "left"}},
        ]})

    def tap_text_editor_raw(self):
        x, y = 77, 130
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {
                "axis": "x", "value": x * 32767 // (self.width - 1)
            }},
            {"type": "abs", "data": {
                "axis": "y", "value": y * 32767 // (self.height - 1)
            }},
            {"type": "btn", "data": {"down": True, "button": "left"}},
            {"type": "btn", "data": {"down": False, "button": "left"}},
        ]})

    def tap_calculator(self):
        # Mobile home keeps the first four apps in the dock; Calculator is
        # the second tile in the first grid row on the six-column layout.
        self.tap(200, 130)

    def tap_calculator_raw(self):
        x, y = 200, 130
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {
                "axis": "x", "value": x * 32767 // (self.width - 1)
            }},
            {"type": "abs", "data": {
                "axis": "y", "value": y * 32767 // (self.height - 1)
            }},
            {"type": "btn", "data": {"down": True, "button": "left"}},
            {"type": "btn", "data": {"down": False, "button": "left"}},
        ]})

    def tap_home(self):
        self.tap(self.width // 2, self.height - 24)

    def scope_count(self):
        output = self.command(
            "ls -1 /sys/fs/cgroup/system/desktop-session/0/apps >/tmp/scope-list "
            "2>/dev/null; status=$?; "
            "if test $status -eq 0 || test $status -eq 1; then "
            "count=0; while read name; do case \"$name\" in "
            "''|*[!0-9]*) ;; *) count=$((count + 1));; esac; "
            "done </tmp/scope-list; "
            "echo $count; else false; fi",
            timeout=20,
        )
        counts = [int(line) for line in output.splitlines()
                  if line.strip().isdigit()]
        if not counts:
            raise AssertionError(output)
        return counts[-1]

    def wait_scope_removed(self, scope):
        path = f"/sys/fs/cgroup/system/desktop-session/0/apps/{scope}"
        for wait in Wait(f"app session scope {scope} removed", timeout=20).poll(
            self.wait_diagnostics
        ):
            self.check_running()
            output = self.command(
                f"cat {path}/cgroup.events >/dev/null 2>/dev/null; "
                "status=$?; if test $status -eq 0; then echo present; "
                "elif test $status -eq 1; then echo absent; else false; fi",
                timeout=5
            )
            if "absent" in output.splitlines():
                return
            try:
                wait.check({**self.wait_diagnostics(), "scope": scope})
            except TimeoutError:
                print(self.command(
                    f"cat {path}/cgroup.procs 2>/dev/null || true"
                ), flush=True)
                print(self.command(
                    "logctl -j -u desktop-session 2>/dev/null || true"
                ), flush=True)
                raise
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
        baseline_scopes = guest.scope_count()
        assert baseline_scopes == 0, baseline_scopes
        guest.command("rm -f /tmp/desktop-app-scope-pids /tmp/desktop-app-scope-exit")
        for number in range(1, loops + 1):
            guest.tap_home()
            guest.tap_fixture()
            launch, descendant, scope = guest.wait_fixture_launch(number)
            print(
                f"launch {number}: leader {launch}, descendant {descendant}, "
                f"scope {scope} present",
                flush=True,
            )
            # The console may not signal an application: have the leader kill itself.
            guest.command("touch /tmp/desktop-app-scope-exit")
            guest.wait_scope_removed(scope)
            guest.command("rm /tmp/desktop-app-scope-exit")
        logs = guest.command(
            "logctl -j -u desktop-session 2>/dev/null || true"
        )
        assert "desktop-shell: app scope" not in logs
        assert "desktop-shell: Interrupted system call" not in logs
        assert "Device or resource busy" not in logs
        assert "No space left on device" not in logs
        print(
            f"PASS: {loops} mobile app launches and closes left no session scopes",
            flush=True,
        )
        guest.poweroff()
    finally:
        if guest:
            guest.close()


def run_timeout_rescan(build, output):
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
        guest.tap_home()
        guest.tap_calculator_raw()
        before = guest.screenshot("timeout-home").read_bytes()
        guest.swipe(guest.width // 2, 4, guest.width // 2,
                    guest.height // 2)
        after = guest.screenshot("timeout-shade").read_bytes()
        assert after != before, "shade screendump did not change"
        calculator_pid = guest.wait_task_pid("Calculator")
        time.sleep(6.0)
        guest.swipe(guest.width // 2, guest.height // 2, guest.width // 2, 4)
        guest.wait_visible_task()
        logs = guest.command("logctl -j -u desktop-session 2>/dev/null || true")
        assert re.search(r"desktop-shell: app first frame .*calculator", logs), logs
        print("PASS: a shaded launch stays foreground after the five-second timeout",
              flush=True)
        guest.command(f"kill -KILL {calculator_pid} 2>/dev/null || true")
        guest.poweroff()
    finally:
        if guest:
            guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--loops", type=int, default=40)
    parser.add_argument("--timeout-rescan", action="store_true")
    args = parser.parse_args()
    if args.loops < 9 and not args.timeout_rescan:
        parser.error("--loops must exceed the per-owner scope quota")
    args.output.mkdir(parents=True, exist_ok=True)
    if args.timeout_rescan:
        run_timeout_rescan(args.build.resolve(), args.output.resolve())
    else:
        run(args.build.resolve(), args.output.resolve(), args.loops)


if __name__ == "__main__":
    main()
