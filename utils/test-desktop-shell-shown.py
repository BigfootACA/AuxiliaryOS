#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that a QEMU desktop session really puts the desktop shell on screen."""

import argparse
import json
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import re
import time

spec = spec_from_file_location("desktop", Path(__file__).with_name("test-busmgr-desktop.py"))
desktop = module_from_spec(spec)
spec.loader.exec_module(desktop)

WIDTH, HEIGHT = 1024, 768
WATCH_SIZE = 320


def scene(guest):
    for line in guest.command("busctl --json get /desktop/wm/0 Scene").splitlines():
        if line.startswith('{"version":'):
            return json.loads(line)["value"]
    raise RuntimeError("the window manager publishes no Scene")


def app_stays_active(guest, what):
    # A focused shell is not a task, so a Scene with no active window means the keys were taken from it.
    for _ in range(5):
        time.sleep(1)
        if not scene(guest)["active"]:
            raise RuntimeError(f"the shell took the keys from an application {what}")
    print(f"PASS an application {what} keeps the keys", flush=True)


def app_keeps_focus(guest):
    """The shell leaves an application its keys, and takes them back when the user goes Home."""
    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "desktop"})
    guest.launch("ipcbus")
    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "mobile"})
    for _ in desktop.Wait("the mobile layout is up", 60).poll(guest.wait_diagnostics):
        if scene(guest)["policy"] == "mobile":
            break
        time.sleep(0.2)
    app_stays_active(guest, "open across a mode change")
    # The navigation bar is the shell's window: its keyboard button must not take the keys from the application.
    guest.click(1000, 744)
    app_stays_active(guest, "under the navigation bar's keyboard button")
    guest.control("send-key", {"keys": [{"type": "qcode", "data": "menu"}]})
    for _ in desktop.Wait("Home takes the keys from the application", 60).poll(guest.wait_diagnostics):
        if not scene(guest)["active"]:
            break
        time.sleep(1)
    key_reaches_shell(guest, "a key reaches the shell after Home")
    guest.stop_app()
    guest.launch("ipcbus")
    app_stays_active(guest, "started from the home screen")
    guest.stop_app()
    key_reaches_shell(guest, "a key reaches the shell again once the application is gone")


def shell_drawn(guest):
    """A wallpaper in the middle and the dock's coloured icons near the bottom."""
    ppm = guest.screenshot("desktop").read_bytes()
    pixels = ppm[re.match(rb"P6\s+\d+\s+\d+\s+255\s", ppm).end():]

    def pixel(x, y):
        offset = (y * WIDTH + x) * 3
        return pixels[offset:offset + 3]

    dock = {pixel(x, y) for y in range(HEIGHT - 100, HEIGHT - 20)
            for x in range(WIDTH // 4, WIDTH * 3 // 4)}
    return pixel(WIDTH // 2, HEIGHT // 2) != bytes(3) and len(dock) > 64


def still_frame(guest):
    """The screen once it stopped changing, or None while it still moves."""
    before = guest.screenshot("key").read_bytes()
    time.sleep(0.5)
    return before if guest.screenshot("key").read_bytes() == before else None


def key_changes_screen(guest, key):
    before = still_frame(guest)
    if before is None:
        return False
    guest.control("send-key", {"keys": [{"type": "qcode", "data": key}]})
    time.sleep(1)
    return guest.screenshot("key").read_bytes() != before


def key_reaches_shell(guest, what):
    """An arrow key moves the shell's selection there and back; a clock or a hiding pointer changes the screen once."""
    pairs = (("down", "up"), ("right", "left"), ("up", "down"), ("left", "right"))
    for attempt, _ in enumerate(desktop.Wait(what, 60).poll(guest.wait_diagnostics)):
        if all(key_changes_screen(guest, key) for key in pairs[attempt % len(pairs)]):
            print("PASS " + what, flush=True)
            return


def watch_body(guest):
    """The watch screen below its status line once it stopped changing, or None while it still moves."""
    frame = still_frame(guest)
    return frame and frame[-WATCH_SIZE * 3 * (WATCH_SIZE * 2 // 3):]


def watch_stays_itself(guest):
    """The watch screen is the same after a change of mode, and its notifications open and close over it."""
    def shows(home, same, what):
        for _ in desktop.Wait(what, 60).poll(guest.wait_diagnostics):
            body = watch_body(guest)
            if body and (body == home) == same:
                return

    def mode(value):
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": value})

    for _ in desktop.Wait("the watch home screen is still", 60).poll(guest.wait_diagnostics):
        if home := watch_body(guest):
            break
    mode("mobile")
    shows(home, False, "the phone's home screen takes the watch's place")
    mode("watch")
    shows(home, True, "the watch home screen comes back with nothing over it")
    guest.click(WATCH_SIZE // 2, 44)
    shows(home, False, "a tap on the status line opens the watch's notifications")
    guest.click(WATCH_SIZE // 2, 44)
    shows(home, True, "another tap goes back to the watch home screen")
    print("PASS a change of mode and the notifications leave the watch home screen as it was", flush=True)


def missed_change_shows(guest):
    """A change of settings the shell could not read when it was told of it shows once it can."""
    home = None
    for _ in desktop.Wait("the watch home screen is still", 60).poll(guest.wait_diagnostics):
        if home := watch_body(guest):
            break
    guest.command("kill -STOP $(pidof desktop-shell)")
    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "mobile"})
    guest.command("kill -STOP $(pidof confd)")
    guest.command("kill -CONT $(pidof desktop-shell)")
    time.sleep(8)
    if watch_body(guest) not in (None, home):
        raise RuntimeError("the shell read its settings from a service that was stopped")
    guest.command("kill -CONT $(pidof confd)")
    for _ in desktop.Wait("the shell shows the change it could not read", 60).poll(guest.wait_diagnostics):
        body = watch_body(guest)
        if body and body != home:
            break
    guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "watch"})
    print("PASS a change of settings missed while their service hung shows afterwards", flush=True)


def watch_takes_keys(build, output):
    """The watch layout is refused above 320 dp, so it gets a screen of its own size, worked with buttons."""
    output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop(build, output, WATCH_SIZE, WATCH_SIZE, initrd="test-initramfs.cpio")
    try:
        guest.command("busctl --timeout 300000 wait /system/config Set")
        for key, value in (("dpi", 160), ("watch_input", "buttons"), ("mode", "watch")):
            guest.call("/system/config", "Set", {"path": f"/desktop/shell/{key}", "value": value})
        guest.desktop()
        watch_stays_itself(guest)
        key_reaches_shell(guest, "a key reaches the shell's watch home screen")
        missed_change_shows(guest)
    finally:
        guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    guest = desktop.Desktop(args.build, args.output, WIDTH, HEIGHT, initrd="test-initramfs.cpio")
    try:
        guest.command("busctl --timeout 300000 wait /system/config Set")
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "desktop"})
        guest.desktop()
        for _ in desktop.Wait("the desktop shell is on screen", 60).poll(guest.wait_diagnostics):
            if shell_drawn(guest):
                break
            time.sleep(1)
        # A shell the window manager does not know as its own is listed with the applications.
        if any(task["title"] == "Desktop Shell" for task in scene(guest)["tasks"]):
            raise RuntimeError("the desktop shell is listed as an ordinary window")
        print("PASS the desktop shell is drawn and is not an ordinary window", flush=True)
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "mobile"})
        key_reaches_shell(guest, "a key reaches the shell's mobile home screen")
        app_keeps_focus(guest)
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": "desktop"})
        guest.control("send-key", {"keys": [{"type": "qcode", "data": "menu"}]})
        key_reaches_shell(guest, "a soft keyboard key reaches the open desktop launcher")
    finally:
        guest.close()
    watch_takes_keys(args.build, args.output / "watch")


if __name__ == "__main__":
    main()
