#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that the delegated desktop's lock screen keeps the focus, input and trees of what is behind it."""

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


def service_windows(guest):
    """The windows whose trees the session's own accessibility service can read now, and what they say."""
    log = "/run/desktop-session-assistive.log"
    seen = int(re.search(r"^(\d+)\r?$", guest.command(f"wc -l < {log}"), re.MULTILINE)[1])
    guest.command("kill -USR1 $(pidof assistive)")
    previous = None
    for _ in desktop.Wait("accessibility snapshot", 60).poll(guest.wait_diagnostics):
        lines = [line.strip() for line in guest.command(f"tail -n +{seen + 1} {log}").splitlines()
                 if re.match(r"window \d+ node ", line)]
        if lines and lines == previous:
            tree = "\n".join(lines)
            return set(re.findall(r'^window \d+ node \d+ window "([^"]*)"', tree, re.MULTILINE)), tree
        previous = lines
        time.sleep(0.2)


def check_readers(guest, locked, when):
    """An ordinary account and the adb shell's read no tree; the service reads the lock screen's alone when locked."""
    for uid in (1000, 2000):
        reply = guest.command(f"confmgr-drop {uid} {uid} assistive --once --print; true")
        if " node " in reply or not re.search(r"assistive: (window client open|accessibility claim): "
                                              r"(Operation not permitted|Permission denied)", reply):
            raise RuntimeError(f"uid {uid} is not refused the accessibility trees {when}: {reply!r}")
    windows, tree = service_windows(guest)
    if locked and (windows != {"Lock Screen"} or "Swipe up to unlock" not in tree):
        raise RuntimeError(f"the accessibility service reads {sorted(windows)} {when}")
    if not locked and not {"Desktop Shell", "Bus Manager"} <= windows:
        raise RuntimeError(f"the accessibility service reads only {sorted(windows)} {when}")
    print(f"PASS {when} the accessibility service reads {sorted(windows)} and other accounts nothing", flush=True)


def manager_pid(guest):
    found = re.search(r'"pid":(\d+)', guest.command(
        "busctl --json list /desktop/wm/0 | tr '}' '\\n' | grep '\"name\":\"Scene\"'; true"))
    return found and int(found[1])


def replace_manager(guest):
    """Kills the window manager: nothing behind the lock can be read meanwhile, and the next one is locked."""
    old = manager_pid(guest)
    guest.command(f"kill -KILL {old}")
    windows, _ = service_windows(guest)
    if windows != {"Lock Screen"}:
        raise RuntimeError(f"without its window manager a locked output shows {sorted(windows)}")
    for _ in desktop.Wait("a new window manager holds the lock", 60).poll(guest.wait_diagnostics):
        if manager_pid(guest) not in (None, old):
            try:
                if scene(guest)["locked"]:
                    break
            except RuntimeError:
                pass
        time.sleep(0.2)


def replace_shell(guest):
    """Kills the shell with its lock screen: the output stays locked, and the next shell brings one up."""
    def pids():
        return set(re.findall(r"^\d[\d ]*", guest.command("pidof desktop-shell; true"), re.MULTILINE))

    old = pids()
    guest.command("kill -KILL $(pidof desktop-shell)")
    waited = False
    for _ in desktop.Wait("a new shell shows its lock screen", 60).poll(guest.wait_diagnostics):
        value = scene(guest)
        if not value["locked"]:
            raise RuntimeError(f"the output unlocked by itself without its shell: {value!r}")
        waited = waited or value["lockPending"]
        if waited and not value["lockPending"] and pids() - old:
            return
        time.sleep(0.2)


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
        check_readers(guest, False, "before the lock")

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
        check_readers(guest, True, "while locked")
        replace_manager(guest)
        check_readers(guest, True, "with a new window manager")
        guest.screenshot("locked-manager")
        replace_shell(guest)
        check_readers(guest, True, "with a new shell")
        guest.screenshot("locked-shell")

        swipe_up(guest)
        value = until(guest, lambda value: not value["locked"] and value["active"] is not None,
                      "unlocking returns the focus to an application")
        guest.screenshot("unlocked")
        check_readers(guest, False, "after unlocking")
        print(f"PASS the lock screen holds focus and input, before {before['active']}, after {value['active']}",
              flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
