#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Bluetooth service, memory bonds and Settings in the QEMU desktop."""
import argparse
from collections import deque
import importlib.util
import json
from pathlib import Path
import re
import shlex
import time
from test_wait import Wait, condition_name

PAIRING_BUDGET = 28


class EventStream:
    def __init__(self, guest, path):
        self.guest = guest
        self.path = path
        self.next_line = 1
        self.pending = deque()
        self.last_line = ""

    def wait(self, match_line, description, budget=None):
        wait = budget or Wait(description)
        while True:
            remaining = wait.check({"waiting_for": description,
                                    "last_event": self.last_line[:512],
                                    **self.guest.wait_diagnostics()})
            if self.pending:
                self.last_line = self.pending.popleft()
                result = match_line(self.last_line)
                if result is not None:
                    wait.check()
                    return result
                continue
            output = self.guest.command(
                f"echo __BT_EVENTS_BEGIN__; tail -n +{self.next_line} "
                f"{shlex.quote(self.path)}; echo; echo __BT_EVENTS_END__", remaining)
            data = re.search(r'^__BT_EVENTS_BEGIN__\r?\n(.*?)\r?\n__BT_EVENTS_END__\r?$',
                             output, re.M | re.S)
            if not data:
                raise RuntimeError(f"missing event log delimiters for {self.path}")
            lines = data[1].split("\n")[:-1]
            self.next_line += len(lines)
            self.pending.extend(line.rstrip("\r") for line in lines)
            if not lines:
                time.sleep(min(0.05, wait.check()))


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

    def await_state(predicate, budget=None):
        value = None
        wait = budget or Wait("Bluetooth state: " + condition_name(predicate))
        for _ in wait.poll(
                lambda: {"bluetooth": value, **guest.wait_diagnostics()}):
            value = state()
            if "Adapters" in value and "Devices" in value and predicate(value):
                return value

    def call(path, method, value=None, budget=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        timeout = budget.check(guest.wait_diagnostics()) if budget else None
        timeout_ms = max(1, int(timeout * 1000)) if timeout else 300000
        output = clean_guest_output(guest.command(
            f"busctl --json --timeout {timeout_ms} call {path} {method}{args}",
            timeout))
        for line in output.splitlines():
            if line.startswith('{"status":'):
                reply = json.loads(line)
                if reply.get("status", 0) < 0 or "value" not in reply:
                    raise RuntimeError(reply)
                return reply["value"]
        raise RuntimeError(output)

    guest.call = call

    def key(name, budget=None):
        for down in (True, False):
            timeout = budget.check(guest.wait_diagnostics()) if budget else None
            guest.control("input-send-event", {"events": [{
                "type": "key", "data": {"down": down,
                                       "key": {"type": "qcode", "data": name}}
            }]}, timeout=timeout)

    def focus_identity(line):
        return re.sub(r"^window (\d+) node \d+ ", r"window \1 ", line)

    def await_focus(predicate, budget=None):
        def match_focus(line):
            if re.match(r'^window \d+ node \d+ \S.* focused "', line):
                if predicate(line):
                    return line
            return None

        nonlocal current_focus
        current_focus = focus_events.wait(match_focus, "Settings focus: " +
                                          condition_name(predicate), budget)
        return current_focus

    def tab_to(predicate, budget=None):
        if predicate(current_focus):
            return current_focus
        for _ in range(40):
            previous = focus_identity(current_focus)
            key("tab", budget)
            line = await_focus(
                lambda current: focus_identity(current) != previous, budget)
            if predicate(line):
                return line
        raise AssertionError("unreachable Settings control: " + condition_name(predicate))

    def watch_state(predicate, budget=None):
        def match_state(line):
            if not line.startswith('{"type":"changed","path":"/system/bluetooth","name":"State",'):
                return None
            value = json.loads(line)["value"]
            if "Adapters" in value and "Devices" in value and predicate(value):
                return value
            return None

        return state_events.wait(match_state, "Bluetooth State event: " +
                                 condition_name(predicate), budget)

    def screenshot(name, budget=None):
        timeout = budget.check(guest.wait_diagnostics()) if budget else None
        guest.control("screendump", {"filename": str(args.output.resolve() / name)},
                      timeout=timeout)

    def enter_digits(digits, draft, budget):
        line = ""
        for digit in digits:
            draft += digit
            key(digit, budget)
            line = await_focus(lambda current: 'text field focused' in current and
                               current.endswith(f'value "{draft}"'), budget)
        return line

    def pairing(device, prompt):
        budget = Wait(f"{prompt} for connection {device['Connection']}", PAIRING_BUDGET)
        guest.call("/system/bluetooth", "Pair", {"Adapter": adapter, "Arguments": {
            **connection_args(device), "MITM": True}}, budget)
        pending = watch_state(lambda state: any(
            peer["Connection"] == device["Connection"] and peer["Prompt"] == prompt
            for peer in state["Devices"]), budget)
        refresh = tab_to(lambda line: 'button focused "Refresh"' in line, budget)
        key("ret", budget)
        await_focus(lambda line: line != refresh and
                    'button focused "Refresh"' in line, budget)
        return budget, next(peer for peer in pending["Devices"]
                            if peer["Connection"] == device["Connection"])

    def confirm_pairing(device, screenshot_name, budget):
        tab_to(lambda focus: 'button focused "Confirm pairing' in focus, budget)
        screenshot(screenshot_name, budget)
        key("ret", budget)
        watch_state(lambda state: any(
            peer["Connection"] == device["Connection"] and peer["Paired"]
            for peer in state["Devices"]), budget)
        print(f"PASS: Settings paired connection {device['Connection']} in "
              f"{time.monotonic() - budget.started:.2f}s", flush=True)

    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       cmdline="loglevel=6 bluetooth_vhci", initrd="test-initramfs.cpio",
                       smp=args.smp)
        state_events = EventStream(guest, "/tmp/bluetooth-state.events")
        focus_events = EventStream(guest, "/tmp/bluetooth-focus.events")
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
        unblocked = await_state(lambda s: s["Adapters"][0]["Powered"] and
                                not s["Adapters"][0]["Blocked"],
                                Wait("rfkill unblock powers the adapter", 10))
        assert unblocked["Adapters"][0]["Powered"]
        guest.call("/system/bluetooth", "SetPowered", {"Adapter": adapter, "Arguments": False})
        await_state(lambda s: not s["Adapters"][0]["Powered"],
                    Wait("Bluetooth power off", 10))
        guest.call("/system/bluetooth", "SetPowered", {"Adapter": adapter, "Arguments": True})
        await_state(lambda s: s["Adapters"][0]["Powered"] and
                    not s["Adapters"][0]["Blocked"],
                    Wait("Bluetooth power on", 10))
        print("PASS: Bluetooth rfkill unblock and power off/on restore Powered", flush=True)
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
        try:
            for _ in Wait(f"desktop supervisor {supervisor} exits", 30).poll(guest.wait_diagnostics):
                output = guest.command(
                    f"if kill -0 {supervisor} 2>/dev/null; then echo LIVE; else echo GONE; fi"
                )
                if "GONE" in output.splitlines():
                    break
        except TimeoutError:
            pass
        processes = guest.command(
            "cat /sys/fs/cgroup/esysmgr/desktop-session/cgroup.procs 2>/dev/null || true"
        )
        for pid in processes.split():
            if pid.isdigit():
                guest.command(f"kill {pid} 2>/dev/null || true")
        for _ in Wait("desktop session cgroup empties", 30).poll(guest.wait_diagnostics):
            output = guest.command(
                "cat /sys/fs/cgroup/esysmgr/desktop-session/cgroup.procs "
                "2>/dev/null || true"
            )
            if not any(re.fullmatch(r"[0-9 ]+", line.strip())
                       for line in output.splitlines()):
                break
        for _ in Wait("desktop window manager exits", 30).poll(guest.wait_diagnostics):
            try:
                guest.command("busctl --timeout 100 call /desktop/wm/0 List")
            except RuntimeError:
                break
        for process_name in (
                "desktop-session", "desktopd", "desktop-shell", "window-manager"):
            processes = guest.command(f"pidof {process_name} || true")
            for pid in (pid for line in processes.splitlines() for pid in line.split()
                        if pid.isdigit()):
                guest.command(f"kill {pid} 2>/dev/null || true")
            for _ in Wait(f"{process_name} exits", 30).poll(guest.wait_diagnostics):
                if not any(re.fullmatch(r"[0-9 ]+", line.strip())
                           for line in guest.command(
                               f"pidof {process_name} || true").splitlines()):
                    break
        guest.command(
            "for entry in $(ps -eo pid=,comm= 2>/dev/null); do "
            "set -- $entry; case \"$2\" in desktop-session|desktopd|desktop-shell|"
            "window-manager|assistive) kill \"$1\" 2>/dev/null || true;; esac; done"
        )
        assistive = guest.command("pidof assistive || true")
        for pid in (pid for line in assistive.splitlines() for pid in line.split()
                    if pid.isdigit()):
            guest.command(f"kill {pid} 2>/dev/null || true")
        for _ in Wait("old assistive service exits", 30).poll(guest.wait_diagnostics):
            if not any(re.fullmatch(r"[0-9 ]+", line.strip())
                       for line in guest.command("pidof assistive || true").splitlines()):
                break
        guest.command("desktop-session --no-assistive &")
        for _ in Wait("replacement desktop shown", 30).poll(guest.wait_diagnostics):
            if '"value":1' in guest.command("busctl --json get /desktop/session DesktopShown || true"):
                break
        guest.command("busctl --json watch /system/bluetooth State "
                      ">/tmp/bluetooth-state.events &")
        watch_state(lambda state: bool(state["Adapters"]))
        assistive = guest.command("pidof assistive || true")
        for pid in (pid for line in assistive.splitlines() for pid in line.split()
                    if pid.isdigit()):
            guest.command(f"kill {pid} 2>/dev/null || true")
        for _ in Wait("replacement assistive service exits", 30).poll(guest.wait_diagnostics):
            output = guest.command("pidof assistive || true")
            if not any(re.fullmatch(r"[0-9 ]+", line.strip())
                       for line in output.splitlines()):
                break
        guest.command("assistive --print >/tmp/bluetooth-focus.events 2>&1 &")
        focus_events.wait(lambda line: re.match(
            r"^claimed accessibility owner ", line),
                          "assistive claims accessibility")
        guest.command("settings >/tmp/bluetooth-settings.log 2>&1 &")
        theme = focus_events.wait(lambda line: re.match(
            r'^window (\d+) node \d+ button focused "Theme', line), "Settings opens")
        settings_window = theme[1]
        current_focus = theme[0]
        screenshot("home.ppm")
        tab_to(lambda line: 'button focused "Bluetooth' in line)
        key("ret")
        await_focus(lambda line: 'button focused "Back' in line)
        screenshot("bluetooth.ppm")

        device = connect_peer("01:02:03:04:05:06")
        budget, prompt = pairing(device, "UserConfirmRequest")
        assert prompt["Value"] == 123456
        confirm_pairing(device, "pairing.ppm", budget)
        guest.command("test ! -e /var/lib/bluetooth/keys")
        guest.call("/system/bluetooth", "Disconnect", {
            "Adapter": adapter, "Arguments": connection_args(device)})

        device = connect_peer("01:02:03:04:05:07")
        budget, _ = pairing(device, "UserPasskeyRequest")
        tab_to(lambda line: 'text field focused' in line, budget)
        key("ret", budget)
        draft = enter_digits("123", "", budget)
        guest.call("/system/bluetooth", "StopDiscovery", {"Adapter": adapter}, budget)
        guest.call("/system/bluetooth", "StartDiscovery", {"Adapter": adapter}, budget)
        guest.call("/system/bluetooth", "SetConnectable", {
            "Adapter": adapter, "Arguments": True}, budget)
        watch_state(lambda state: any(
            entry["Path"] == adapter and entry["Connectable"]
            for entry in state["Adapters"]), budget)
        await_focus(lambda line: line != draft and
                    'text field focused' in line and line.endswith('value "123"'), budget)
        enter_digits("456", "123", budget)
        key("ret", budget)
        confirm_pairing(device, "passkey.ppm", budget)
        guest.call("/system/bluetooth", "Disconnect", {
            "Adapter": adapter, "Arguments": connection_args(device)})
        output = guest.command("pidof settings")
        settings_pids = []
        for line in output.splitlines():
            value = line.split('# ', 1)[-1].strip()
            if value and all(pid.isdigit() for pid in value.split()):
                settings_pids.extend(value.split())
        assert settings_pids, output
        guest.command(f"kill {settings_pids[-1]}")
        guest.command("esysctl stop bluetoothd")
        guest.command("bluetoothd-secret-selftest save")
        assert "PASS: Bluetooth real secret save" in guest.history
        guest.command("esysctl restart confd")
        guest.command("busctl --timeout 300000 wait /system/secrets Open")
        guest.command("bluetoothd-secret-selftest restore")
        assert "PASS: Bluetooth real secret restore" in guest.history
        guest.command("esysctl restart bluetoothd")
        expected_bonds = {"01:02:03:04:05:06", "01:02:03:04:05:07",
                          "01:02:03:04:05:08"}
        restored = await_state(lambda s: expected_bonds <= {
            d["Address"] for d in s.get("Devices", []) if d["Paired"]})
        assert expected_bonds <= {
            d["Address"] for d in restored["Devices"] if d["Paired"]}
        assert "secret backend is not open" not in guest.history, \
            "a pending secret backend is a startup dependency, not a warning"
        print("PASS: Bluetooth power cycles, pairing, secret restore, rfkill and live passkey drafts", flush=True)
    except Exception:
        if guest.serial:
            try:
                guest.control("screendump", {"filename": str(args.output.resolve() / "failed.ppm")},
                              timeout=5)
                print(guest.command("cat /tmp/bluetooth-settings.log", timeout=5), flush=True)
            except Exception:
                pass
        raise
    finally:
        guest.close()


if __name__ == "__main__":
    main()
