#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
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
                self.assert_fixture_scope(descendant)
                return leader, descendant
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

    def assert_fixture_scope(self, pid):
        output = self.command(
            f"cat /proc/{pid}/cgroup 2>/dev/null || true"
        )
        if "::/esysmgr/sessions/" not in output:
            raise AssertionError(
                f"detached fixture {pid} escaped its app scope: {output!r}"
            )

    def tap_fixture(self):
        # The fixture follows the eight pinned apps and the first eight
        # alphabetic entries, placing it at the first tile of the third row.
        self.tap(77, 340)

    def tap_home(self):
        self.tap(self.width // 2, self.height - 24)

    def scope_count(self):
        output = self.command(
            "find /sys/fs/cgroup/esysmgr/sessions -mindepth 1 "
            "-maxdepth 1 -type d 2>/dev/null | wc -l"
        )
        counts = [int(line) for line in output.splitlines()
                  if line.strip().isdigit()]
        if not counts:
            raise AssertionError(output)
        return counts[-1]

    def wait_scopes_empty(self):
        for wait in Wait("app session scopes empty", timeout=20).poll(
            self.wait_diagnostics
        ):
            self.check_running()
            count = self.scope_count()
            if count == 0:
                return
            try:
                wait.check({**self.wait_diagnostics(), "scope_count": count})
            except TimeoutError:
                print(self.command(
                    "for path in $(find /sys/fs/cgroup/esysmgr/sessions "
                    "-mindepth 1 -maxdepth 1 -type d 2>/dev/null); do "
                    "echo $path; cat $path/cgroup.procs 2>/dev/null || true; done"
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
        guest.command("rm -f /tmp/desktop-app-scope-pids")
        for number in range(1, loops + 1):
            guest.tap_home()
            guest.tap_fixture()
            launch, descendant = guest.wait_fixture_launch(number)
            print(
                f"launch {number}: leader {launch}, descendant {descendant}, "
                f"scopes {guest.scope_count()}",
                flush=True,
            )
            guest.command(f"kill -KILL {launch} 2>/dev/null || true")
            guest.wait_scopes_empty()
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
