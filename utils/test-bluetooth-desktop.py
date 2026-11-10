#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Bluetooth service, memory bonds and Settings in the QEMU desktop."""
import argparse
import importlib.util
import json
from pathlib import Path
import re
import shlex
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location(
        "desktop_fixture", Path(__file__).with_name("test-confd-desktop.py"))
    fixture = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fixture)
    args.output.mkdir(parents=True, exist_ok=True)
    guest = fixture.Desktop.__new__(fixture.Desktop)

    def state():
        output = guest.command("busctl --json get /system/bluetooth State || true")
        output = re.sub(r"\[\s*\d+\.\d+\]\s+[A-Z]+: [^\r\n]*\r?\n", "", output)
        for line in output.splitlines():
            if line.startswith('{"version":'):
                return json.loads(line)["value"]
        if "nothing by that name" in output:
            return {}
        raise RuntimeError(output)

    def await_state(predicate):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            value = state()
            if "Adapters" in value and "Devices" in value and predicate(value):
                return value
        raise AssertionError(value)

    def key(name):
        guest.control("send-key", {"keys": [{"type": "qcode", "data": name}],
                                   "hold-time": 100})
        time.sleep(0.15)

    def focus():
        output = guest.command("grep ' focused ' /tmp/bluetooth-a11y.log | tail -n 1")
        return next((line for line in output.splitlines() if line.startswith("window ")), "")

    def await_focus(predicate, timeout=5):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = focus()
            if predicate(line):
                return line
        raise AssertionError("Settings did not focus the requested control")

    def next_focus():
        previous = focus()
        key("tab")
        return await_focus(lambda line: line and line != previous)

    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       cmdline="loglevel=6 bluetooth_vhci", initrd="test-initramfs.cpio")
        initial = await_state(lambda s: bool(s.get("Adapters")))
        assert initial["StoreError"]
        guest.command("bluetoothd-selftest")
        assert re.search(r"bluetoothd key store self test done: [1-9][0-9]* passed, 0 failed", guest.history)
        adapter = initial["Adapters"][0]["Path"]
        guest.call("/system/bluetooth", "SetConnectable", {"Adapter": adapter, "Arguments": True})
        assert state()["Adapters"][0]["Connectable"]
        guest.call("/system/bluetooth", "SetBlocked", {"Adapter": adapter, "Arguments": True})
        blocked = state()["Adapters"][0]
        assert blocked["Blocked"] and not blocked["Powered"]
        guest.call("/system/bluetooth", "SetBlocked", {"Adapter": adapter, "Arguments": False})
        guest.call("/system/bluetooth", "SetPowered", {"Adapter": adapter, "Arguments": True})
        guest.call("/system/bluetooth", "StartDiscovery", {"Adapter": adapter})
        discovered = await_state(lambda s: len([d for d in s["Devices"] if d["LE"]]) == 2)
        identities = [d for d in discovered["Devices"] if d["LE"]]
        assert identities[0]["Address"] == identities[1]["Address"]
        assert {d["AddressType"] for d in identities} == {0, 1}

        def peer(address):
            return next((d for d in state().get("Devices", []) if d["Address"] == address and not d["LE"]), {})

        def connect_peer(address):
            guest.call("/system/bluetooth", "Connect", {"Adapter": adapter, "Arguments": {"Address": address, "LE": False}})
            await_state(lambda s: any(d["Address"] == address and not d["LE"] and d["Connected"] for d in s["Devices"]))
            return peer(address)

        def connection_args(device):
            return {"Handle": device["Handle"], "Connection": device["Connection"]}

        a = connect_peer("01:02:03:04:05:06")
        guest.call("/system/bluetooth", "Pair", {"Adapter": adapter, "Arguments": {**connection_args(a), "MITM": True}})
        await_state(lambda s: any(d["Connection"] == a["Connection"] and d["Prompt"] == "UserConfirmRequest" for d in s["Devices"]))
        guest.call("/system/bluetooth", "Disconnect", {"Adapter": adapter, "Arguments": connection_args(a)})
        b = connect_peer("01:02:03:04:05:08")
        assert a["Handle"] == b["Handle"] and a["Connection"] != b["Connection"]
        guest.call("/system/bluetooth", "Pair", {"Adapter": adapter, "Arguments": {**connection_args(b), "MITM": True}})
        await_state(lambda s: any(d["Connection"] == b["Connection"] and d["Prompt"] == "UserConfirmRequest" for d in s["Devices"]))
        for reply in ({"Accept": True}, {"Accept": False}, {"Accept": True, "Passkey": 123456}):
            payload = shlex.quote(json.dumps({"Adapter": adapter, "Arguments": {**connection_args(a), **reply}}))
            output = guest.command(f"busctl --json call /system/bluetooth UserConfirmReply {payload} || true")
            assert "status -107" in output, output
            current = peer("01:02:03:04:05:08")
            assert current["Connection"] == b["Connection"] and current["Prompt"] == "UserConfirmRequest" and not current["Paired"]
        guest.call("/system/bluetooth", "UserConfirmReply", {"Adapter": adapter, "Arguments": {**connection_args(b), "Accept": True}})
        await_state(lambda s: any(d["Connection"] == b["Connection"] and d["Paired"] for d in s["Devices"]))
        guest.call("/system/bluetooth", "Disconnect", {"Adapter": adapter, "Arguments": connection_args(b)})
        output = guest.command("pidof desktop-session")
        supervisor = next(line for line in output.splitlines() if re.fullmatch(r"[0-9]+", line))
        guest.command("esysctl stop desktop-session")
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            output = guest.command(f"if kill -0 {supervisor} 2>/dev/null; then echo LIVE; else echo GONE; fi")
            if "GONE" in output.splitlines():
                break
        else:
            raise AssertionError("the desktop supervisor did not stop")
        guest.command("desktop-session --no-assistive &")
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if '"value":1' in guest.command("busctl --json get /desktop/session DesktopShown || true"):
                break
        else:
            raise AssertionError("desktop did not become visible")
        guest.command("assistive --print >/tmp/bluetooth-a11y.log 2>&1 &")
        guest.command("settings >/tmp/bluetooth-settings.log 2>&1 &")
        await_focus(lambda line: 'button focused "Theme' in line, timeout=30)
        guest.control("screendump", {"filename": str(args.output.resolve() / "home.ppm")})
        for _ in range(20):
            if re.search(r'button focused "Bluetooth', next_focus()):
                key("ret")
                break
        else:
            raise AssertionError("Bluetooth Settings entry is not reachable")
        await_focus(lambda line: 'button focused "Back' in line)
        guest.control("screendump", {"filename": str(args.output.resolve() / "bluetooth.ppm")})
        guest.call("/system/bluetooth", "Connect", {"Adapter": adapter, "Arguments": {
            "Address": "01:02:03:04:05:06", "LE": False}})
        connected = await_state(lambda s: any(d["Connected"] for d in s["Devices"]))
        device = next(d for d in connected["Devices"] if d["Connected"])
        handle = device["Handle"]
        connection = device["Connection"]
        guest.call("/system/bluetooth", "Pair", {"Adapter": adapter, "Arguments": {"Handle": handle, "Connection": connection, "MITM": True}})
        pending = await_state(lambda s: any(d["Prompt"] == "UserConfirmRequest" for d in s["Devices"]))
        assert next(d for d in pending["Devices"] if d["Connection"] == connection)["Value"] == 123456
        for _ in range(30):
            if 'button focused "Confirm pairing' in next_focus():
                guest.control("screendump", {"filename": str(args.output.resolve() / "pairing.ppm")})
                key("ret")
                break
        else:
            raise AssertionError("pairing confirmation is not reachable in Settings")
        await_state(lambda s: any(d["Paired"] and d["Connection"] == connection for d in s["Devices"]))
        guest.command("test ! -e /var/lib/bluetooth/keys")
        guest.call("/system/bluetooth", "Disconnect", {"Adapter": adapter, "Arguments": {"Handle": handle, "Connection": connection}})
        guest.call("/system/bluetooth", "Connect", {"Adapter": adapter, "Arguments": {
            "Address": "01:02:03:04:05:07", "LE": False}})
        connected = await_state(lambda s: any(d["Connected"] and d["Address"].endswith(":07") for d in s["Devices"]))
        device = next(d for d in connected["Devices"] if d["Connected"] and d["Address"].endswith(":07"))
        handle = device["Handle"]
        connection = device["Connection"]
        guest.call("/system/bluetooth", "Pair", {"Adapter": adapter, "Arguments": {"Handle": handle, "Connection": connection, "MITM": True}})
        await_state(lambda s: any(d["Prompt"] == "UserPasskeyRequest" for d in s["Devices"]))
        for _ in range(40):
            if 'text field focused' in next_focus():
                break
        else:
            raise AssertionError("passkey entry is not reachable in Settings")
        key("ret")
        for digit in "123":
            key(digit)
        await_focus(lambda line: 'text field focused' in line and 'value "123"' in line)
        guest.call("/system/bluetooth", "StopDiscovery", {"Adapter": adapter})
        guest.call("/system/bluetooth", "StartDiscovery", {"Adapter": adapter})
        guest.call("/system/bluetooth", "SetConnectable", {"Adapter": adapter, "Arguments": False})
        time.sleep(2)
        line = focus()
        assert 'text field focused' in line and 'value "123"' in line, "State refresh lost the passkey draft or focus"
        for digit in "456":
            key(digit)
        await_focus(lambda line: 'text field focused' in line and 'value "123456"' in line)
        key("ret")
        for _ in range(40):
            if 'button focused "Confirm pairing' in next_focus():
                guest.control("screendump", {"filename": str(args.output.resolve() / "passkey.ppm")})
                key("ret")
                break
        else:
            raise AssertionError("passkey confirmation is not reachable")
        await_state(lambda s: any(d["Paired"] and d["Address"].endswith(":07") for d in s["Devices"]))
        guest.call("/system/bluetooth", "Disconnect", {"Adapter": adapter, "Arguments": {"Handle": handle, "Connection": connection}})
        guest.command("esysctl restart bluetoothd")
        restarted = await_state(lambda s: bool(s.get("Adapters")))
        assert not any(d["Paired"] for d in restarted["Devices"])
        assert "secret backend is not open" not in guest.history, \
            "a pending secret backend is a startup dependency, not a warning"
        output = guest.command("pidof settings")
        settings_pids = []
        for line in output.splitlines():
            value = line.split('# ', 1)[-1].strip()
            if value and all(pid.isdigit() for pid in value.split()):
                settings_pids.extend(value.split())
        assert settings_pids, output
        settings_pid = settings_pids[-1]
        guest.command(f"kill {settings_pid}")
        guest.command("esysctl stop bluetoothd")
        guest.command("bluetoothd-secret-selftest save")
        assert "PASS: Bluetooth real secret save" in guest.history
        guest.command("esysctl restart confd")
        guest.command("busctl --timeout 300000 wait /system/secrets Open")
        guest.command("bluetoothd-secret-selftest restore")
        assert "PASS: Bluetooth real secret restore" in guest.history
        guest.command("esysctl restart bluetoothd")
        restored = await_state(lambda s: len([d for d in s.get("Devices", []) if d["LE"] and d["Paired"]]) == 2)
        bonds = [d for d in restored["Devices"] if d["LE"] and d["Paired"]]
        assert bonds[0]["Identity"] == bonds[1]["Identity"]
        assert {d["IdentityAddressType"] for d in bonds} == {0, 1}
        assert "secret backend is not open" not in guest.history, \
            "a pending secret backend is a startup dependency, not a warning"
        print("PASS: stale connection replies rejected, current pairing, secret restore, rfkill and live passkey drafts", flush=True)
    except Exception:
        if guest.serial:
            try:
                guest.control("screendump", {"filename": str(args.output.resolve() / "failed.ppm")})
                print(guest.command("cat /tmp/bluetooth-settings.log"), flush=True)
            except Exception:
                pass
        raise
    finally:
        guest.close()


if __name__ == "__main__":
    main()
