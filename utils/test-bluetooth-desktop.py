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
from test_wait import Wait, condition_name

SNAPSHOT_INTERVAL = 0.1
SNAPSHOT_MIN_INTERVAL = 0.25


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--smp", type=int, choices=(1, 2, 4), default=2)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location(
        "desktop_fixture", Path(__file__).with_name("test-confd-desktop.py"))
    fixture = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(fixture)
    args.output.mkdir(parents=True, exist_ok=True)
    guest = fixture.Desktop.__new__(fixture.Desktop)

    def clean_guest_output(output):
        return re.sub(r"\[\s*\d+\.\d+\]\s+[A-Z]+: [^\r\n]*\r?\n", "", output)

    def state():
        output = clean_guest_output(
            guest.command("busctl --json get /system/bluetooth State || true"))
        for line in output.splitlines():
            if line.startswith('{"version":'):
                return json.loads(line)["value"]
        if "nothing by that name" in output:
            return {}
        raise RuntimeError(output)

    def await_state(predicate):
        value = None
        for _ in Wait("Bluetooth state: " + condition_name(predicate)).poll(
                lambda: {"bluetooth": value, **guest.wait_diagnostics()}):
            value = state()
            if "Adapters" in value and "Devices" in value and predicate(value):
                return value

    def call(path, method, value=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        output = clean_guest_output(guest.command(
            f"busctl --json --timeout 300000 call {path} {method}{args}"))
        for line in output.splitlines():
            if line.startswith('{"status":'):
                reply = json.loads(line)
                if reply.get("status", 0) < 0 or "value" not in reply:
                    raise RuntimeError(reply)
                return reply["value"]
        raise RuntimeError(output)

    guest.call = call

    def key(name):
        guest.control("send-key", {"keys": [{"type": "qcode", "data": name}],
                                   "hold-time": 100})
        time.sleep(0.15)

    def accessibility_snapshot(timeout=None):
        try:
            output = clean_guest_output(guest.command(
                "assistive --print --once", timeout))
            if "Resource temporarily unavailable" in output:
                return "", "assistive resource unavailable"
        except RuntimeError as error:
            return "", f"assistive failed: {error}"
        except TimeoutError:
            return "", "assistive one-shot timed out"
        if not output.strip():
            return "", "assistive returned an empty snapshot"
        return output, None

    def snapshot_summary(output, error):
        if error:
            return error
        lines = output.splitlines()
        settings = any(
            re.match(r'^window \d+ node 1 window "Settings"$', line)
            for line in lines)
        focused = next(
            (line for line in lines if " focused " in line), "")
        return (f"lines={len(lines)} settings_window={settings} "
                f"focused={focused or 'none'}")

    snapshot = ""
    snapshot_error = None
    snapshot_summary_text = "no snapshot taken"
    snapshot_ready_at = 0.0
    snapshot_attempt_at = 0.0
    snapshot_generation = -1
    snapshot_settings = ""
    snapshot_focus_line = ""
    snapshot_focus_key = None

    def refresh_accessibility_snapshot(force=False):
        nonlocal snapshot, snapshot_error, snapshot_summary_text
        nonlocal snapshot_ready_at, snapshot_attempt_at
        nonlocal snapshot_generation, snapshot_settings, snapshot_focus_key
        nonlocal snapshot_focus_line
        now = time.monotonic()
        if now - snapshot_attempt_at < SNAPSHOT_INTERVAL:
            time.sleep(SNAPSHOT_INTERVAL - (now - snapshot_attempt_at))
            now = time.monotonic()
        snapshot_attempt_at = now
        if snapshot and not snapshot_error and not force and \
                now - snapshot_ready_at < SNAPSHOT_MIN_INTERVAL:
            return snapshot
        for _ in range(3):
            snapshot, snapshot_error = accessibility_snapshot(30)
            if not snapshot_error:
                break
            snapshot_summary_text = snapshot_error
            snapshot_ready_at = 0.0
            time.sleep(SNAPSHOT_MIN_INTERVAL)
        if snapshot_error:
            raise RuntimeError(snapshot_error + f"; {snapshot_summary_text}")
        snapshot_ready_at = time.monotonic()
        snapshot_summary_text = snapshot_summary(snapshot, snapshot_error)
        snapshot_generation = -1
        snapshot_settings = ""
        snapshot_focus_line = ""
        snapshot_focus_key = None
        lines = snapshot.splitlines()
        window_id = ""
        for line in lines:
            window = re.match(r'^window (\d+) node 1 window "Settings"$', line)
            if window:
                window_id = window[1]
                break
        if window_id:
            header = re.compile(
                rf"window {window_id} pid \d+ nodes \d+ snapshot (\d+)$")
            node_prefix = f"window {window_id} node "
            for line in lines:
                match = header.match(line)
                if match:
                    snapshot_generation = int(match[1])
                if line.startswith(node_prefix):
                    if " focused " in line and snapshot_focus_key is None:
                        snapshot_focus_line = line
                        snapshot_focus_key = focus_identity(line)
        snapshot_settings = window_id
        return snapshot

    def focus_state():
        output = refresh_accessibility_snapshot()
        if snapshot_generation >= 0 and snapshot_settings:
            return (snapshot_generation,
                    snapshot_focus_line,
                    snapshot_focus_key, output)
        lines = output.splitlines()
        window_id = ""
        for line in lines:
            window = re.match(r'^window (\d+) node 1 window "Settings"$', line)
            if window:
                window_id = window[1]
                break
        if not window_id:
            return 0, "", None, output
        header = re.compile(
            rf"window {window_id} pid \d+ nodes \d+ snapshot (\d+)$")
        node_prefix = f"window {window_id} node "
        generation = 0
        focus_line = ""
        focus_key = None
        node_index = 0
        for line in lines:
            match = header.match(line)
            if match:
                generation = int(match[1])
            if line.startswith(node_prefix):
                if " focused " in line and not focus_line:
                    focus_line = line
                node_index += 1
        return generation, focus_line, focus_key, output

    def focus_identity(line):
        match = re.match(r"^window (\d+) node (\d+) ", line)
        if not match:
            return None
        role = re.search(r'(?:group|label|button|text field|list item) "([^"]*)"', line)
        return (match[2], role[1] if role else "")

    def await_focus(predicate):
        line = ""
        for _ in Wait("Bluetooth focus: " + condition_name(predicate)).poll(
                lambda: {"focus": line,
                         "snapshot_summary": snapshot_summary_text,
                         "snapshot_error": snapshot_error,
                         **guest.wait_diagnostics()}):
            _, line, _, _ = focus_state()
            if predicate(line):
                return line

    def await_focus_after(previous_generation, previous_focus):
        line = ""
        for _ in Wait("Bluetooth focus after key").poll(
                lambda: {"focus": line,
                         "snapshot_summary": snapshot_summary_text,
                         "snapshot_error": snapshot_error,
                         **guest.wait_diagnostics()}):
            generation, line, focus_key, _ = focus_state()
            if generation != previous_generation and line and \
                    focus_key != previous_focus:
                return line

    def await_accessibility(text):
        output = refresh_accessibility_snapshot(force=True)
        for _ in Wait("Bluetooth accessibility: " + text).poll(
                lambda: {"contains": text in output,
                         "snapshot_summary": snapshot_summary_text,
                         "snapshot_error": snapshot_error,
                         **guest.wait_diagnostics()}):
            if text in output:
                return
            output = refresh_accessibility_snapshot(force=True)

    def next_focus():
        generation, _, previous, _ = focus_state()
        key("tab")
        return await_focus_after(generation, previous)

    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       cmdline="loglevel=6 bluetooth_vhci", initrd="test-initramfs.cpio",
                       smp=args.smp)
        selftest = None
        for _ in Wait("vm-host self test completion").poll(guest.wait_diagnostics):
            selftest = re.search(
                r"vm-host self test: ([0-9]+) passed, ([0-9]+) failed", guest.history)
            if selftest:
                assert int(selftest[1]) > 0 and int(selftest[2]) == 0, selftest.group(0)
                break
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
        for _ in Wait(f"desktop supervisor {supervisor} exits").poll(guest.wait_diagnostics):
            output = guest.command(f"if kill -0 {supervisor} 2>/dev/null; then echo LIVE; else echo GONE; fi")
            if "GONE" in output.splitlines():
                break
        guest.command("desktop-session --no-assistive &")
        for _ in Wait("replacement desktop shown").poll(guest.wait_diagnostics):
            if '"value":1' in guest.command("busctl --json get /desktop/session DesktopShown || true"):
                break
        guest.command("settings >/tmp/bluetooth-settings.log 2>&1 &")
        await_focus(lambda line: 'button focused "Theme' in line)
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
        await_accessibility("Confirm pairing")
        for _ in range(30):
            if re.search(r'button focused "Confirm pairing', next_focus()):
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
        await_accessibility("Confirm pairing")
        await_accessibility("text field")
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
        line = focus_state()[1]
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
