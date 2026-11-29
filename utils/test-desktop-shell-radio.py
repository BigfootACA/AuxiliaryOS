#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise desktop-shell radio discovery and service-backed quick settings."""

import argparse
import json
from pathlib import Path
import importlib.util
import time

from test_wait import Wait


def load_desktop():
    path = Path(__file__).with_name("test-confd-desktop.py")
    spec = importlib.util.spec_from_file_location("desktop_fixture", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Desktop


def state(guest):
    output = guest.command("busctl --json get /system/bluetooth State || true")
    for line in output.splitlines():
        if line.startswith('{"version":'):
            return json.loads(line)["value"]
    return {}


def accessibility(guest):
    output = guest.command("assistive --once --print")
    return output


def restart_without_assistive(guest):
    previous = guest.command("pidof desktop-session || true").split()
    supervisor = next((pid for pid in previous if pid.isdigit()), None)
    guest.command("esysctl stop desktop-session")
    if supervisor:
        for _ in Wait("old desktop-session exits").poll(guest.wait_diagnostics):
            if "GONE" in guest.command(
                    f"if kill -0 {supervisor} 2>/dev/null; then echo LIVE; else echo GONE; fi"):
                break
    guest.command("desktop-session --no-assistive &")
    for _ in Wait("desktop-session replacement").poll(guest.wait_diagnostics):
        shown = guest.command(
            "busctl --json get /desktop/session DesktopShown || true")
        if '"value":1' in shown and guest.command("pidof desktop-shell || true").strip():
            return
        time.sleep(0.1)
    raise TimeoutError("replacement desktop did not appear")


def open_mobile_shade(guest):
    guest.call("/system/config", "Set", {
        "path": "/desktop/shell/mode", "value": "mobile"
    })
    time.sleep(0.5)
    guest.click(100, 15)
    tree = ""
    for _ in Wait("desktop-shell quick settings tree").poll(
            guest.wait_diagnostics):
        tree = accessibility(guest)
        if 'button "Theme' in tree:
            return tree
        guest.command("true")
    raise AssertionError("desktop-shell accessibility tree did not appear")


def run_case(Desktop, build, output, name, qemu_args=(), cmdline="loglevel=6"):
    output.mkdir(parents=True, exist_ok=True)
    guest = Desktop.__new__(Desktop)
    try:
        guest.__init__(build, output, qemu_args=qemu_args, cmdline=cmdline)
        guest.desktop()
        restart_without_assistive(guest)
        tree = open_mobile_shade(guest)
        assert 'checkbox "WiFi"' not in tree, name
        assert 'button "Theme' in tree, (name, tree)
        if name == "bluetooth-fixture":
            assert 'checkbox "Bluetooth"' in tree, tree
            initial = state(guest)
            adapters = initial.get("Adapters", [])
            assert adapters, initial
            before = adapters[0]["Powered"]
            guest.click(300, 100)
            for _ in Wait("Bluetooth quick setting method").poll(
                    guest.wait_diagnostics):
                current = state(guest).get("Adapters", [])
                if current and current[0]["Powered"] != before:
                    break
                guest.command("true")
            else:
                raise AssertionError("Bluetooth quick setting did not change Powered")
            guest.click(300, 100)
            for _ in Wait("Bluetooth quick setting restore").poll(
                    guest.wait_diagnostics):
                current = state(guest).get("Adapters", [])
                if current and current[0]["Powered"] == before:
                    break
                guest.command("true")
            else:
                raise AssertionError("Bluetooth quick setting did not restore Powered")
            print("PASS desktop-shell-radio bluetooth fixture: Bluetooth tile and "
                  "SetPowered toggle", flush=True)
        else:
            assert 'checkbox "Bluetooth"' not in tree, tree
            print(f"PASS desktop-shell-radio {name}: no false radio tiles", flush=True)
    finally:
        if hasattr(guest, "process"):
            guest.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    Desktop = load_desktop()
    build = args.build.resolve()
    run_case(Desktop, build, args.output / "no-net", "no-net")
    run_case(
        Desktop, build, args.output / "virtio-net", "virtio-net",
        qemu_args=("-nic", "none", "-netdev", "user,id=net0",
                   "-device", "virtio-net-pci,netdev=net0"),
    )
    run_case(
        Desktop, build, args.output / "bluetooth-fixture", "bluetooth-fixture",
        cmdline="loglevel=6 bluetooth_vhci",
    )
    print("desktop-shell-radio: all named fixtures passed", flush=True)


if __name__ == "__main__":
    main()
