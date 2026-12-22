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

PAIRING_BUDGET = 120
CONFIRM_BUDGET = 60
CONNECT_BUDGET = 180
# The assistive service's focus trace, asked for with ktest_assistive_trace=1.
FOCUS_TRACE = "/tmp/ktest-assistive-focus"


def traced_focus(line):
    """A trace line puts the control's position before the event; a redrawn control has a new node id."""
    match = re.match(r'^\d+ (window \d+ node \d+ \S.* focused ".*?)\r?$', line)
    return match[1] if match else None


class EventStream:
    def __init__(self, guest, path):
        self.guest = guest
        self.path = path
        self.next_line = 1
        self.pending = deque()
        self.last_line = ""

    def wait(self, match_line, description, budget=None, on_empty=None):
        wait = budget or Wait(description)
        while True:
            remaining = wait.check({"waiting_for": description,
                                    "last_event": self.last_line[:512],
                                    **self.guest.wait_diagnostics()})
            if self.pending:
                focus = []
                while self.pending:
                    self.last_line = self.pending.popleft()
                    if traced_focus(self.last_line):
                        focus.append(traced_focus(self.last_line))
                result = match_line(focus[-1]) if focus else None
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
                if on_empty:
                    on_empty(wait)
                time.sleep(min(0.05, wait.check()))

    def latest_focus(self, wait):
        latest = None
        while self.pending:
            self.last_line = self.pending.popleft()
            latest = traced_focus(self.last_line) or latest
        remaining = wait.check({"last_event": self.last_line[:512],
                                **self.guest.wait_diagnostics()})
        output = self.guest.command(
            f"echo __BT_EVENTS_BEGIN__; tail -n +{self.next_line} "
            f"{shlex.quote(self.path)}; echo; echo __BT_EVENTS_END__", remaining)
        data = re.search(
            r'^__BT_EVENTS_BEGIN__\r?\n(.*?)\r?\n__BT_EVENTS_END__\r?$',
            output, re.M | re.S)
        if not data:
            raise RuntimeError(f"missing event log delimiters for {self.path}")
        lines = data[1].split("\n")[:-1]
        self.next_line += len(lines)
        for line in lines:
            line = line.rstrip("\r")
            self.last_line = line
            latest = traced_focus(line) or latest
        return latest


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
        output = re.sub(r"assistive: Operation not permitted\r?\n", "", output)
        return re.sub(r"\[\s*\d+\.\d+\]\s+[A-Z]+: [^\r\n]*\r?\n", "", output)

    def state(budget=None):
        output = ""
        for attempt in range(3):
            timeout = budget.check(guest.wait_diagnostics()) if budget else None
            output = clean_guest_output(
                guest.command("busctl --json get /system/bluetooth State || true", timeout))
            for line in output.splitlines():
                if line.startswith('{"version":'):
                    try:
                        return json.loads(line)["value"]
                    except (json.JSONDecodeError, KeyError):
                        break
            if "nothing by that name" in output:
                return {}
            if attempt < 2:
                time.sleep(0.05)
        raise RuntimeError(output)

    def await_state(predicate, budget=None):
        value = None
        wait = budget or Wait("Bluetooth state: " + condition_name(predicate))
        for _ in wait.poll(
                lambda: {"bluetooth": value, **guest.wait_diagnostics()}):
            value = state(wait)
            if "Adapters" in value and "Devices" in value and predicate(value):
                return value

    def settings_window_active(budget):
        timeout = budget.check(guest.wait_diagnostics())
        output = clean_guest_output(guest.command(
            "busctl --json get /desktop/wm/0 Scene || true", timeout))
        for line in output.splitlines():
            if not line.startswith('{"version":'):
                continue
            scene = json.loads(line)["value"]
            return any(task.get("title") == "Settings" and
                       task.get("ref") == scene.get("active")
                       for task in scene.get("tasks", []))
        return False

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
    current_focus = ""
    def key(name, budget=None):
        timeout = budget.check(guest.wait_diagnostics()) if budget else None
        guest.control("input-send-event", {"events": [{
            "type": "key", "data": {"down": True,
                                   "key": {"type": "qcode", "data": name}}
        }, {"type": "key", "data": {"down": False,
                                   "key": {"type": "qcode", "data": name}}
        }]}, timeout=timeout)

    def focus_identity(line):
        match = re.match(r"^window (\d+) node (\d+) ", line)
        return match.groups() if match else line

    def click(x, y):
        guest.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        guest.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})

    def await_focus(predicate, budget=None):
        def match_focus(focus):
            return focus if predicate(focus) else None

        nonlocal current_focus
        description = "Settings focus: " + condition_name(predicate)
        wait = budget or Wait(description)
        current_focus = focus_events.wait(match_focus, description, wait)
        return current_focus

    def tab_to(predicate, budget=None):
        nonlocal current_focus
        latest = focus_events.latest_focus(
            budget or Wait("Settings current focus", 10))
        if latest:
            current_focus = latest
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

    def refresh_settings(budget):
        nonlocal current_focus
        refresh = lambda line: 'button focused "Refresh"' in line
        toolbar = lambda line: 'button focused "Back' in line or refresh(line)
        latest = focus_events.latest_focus(budget)
        if latest:
            current_focus = latest
        if not toolbar(current_focus):
            await_focus(toolbar, budget)
        previous = focus_identity(tab_to(refresh, budget))
        key("ret", budget)
        await_focus(lambda line: toolbar(line) and
                    focus_identity(line) != previous, budget)

    def screenshot(name, budget=None):
        timeout = budget.check(guest.wait_diagnostics()) if budget else None
        guest.control("screendump", {"filename": str(args.output.resolve() / name)},
                      timeout=timeout)

    def enter_digits(digits, draft, budget):
        line = ""
        for digit in digits:
            draft += digit
            key(digit, budget)
            guest.command(f"kill -USR1 {guest.assistive_pid}",
                          budget.check(guest.wait_diagnostics()))
            line = await_focus(lambda current: 'text field focused' in current,
                               budget)
        return line

    def pairing(device, prompt):
        budget = Wait(f"{prompt} for connection {device['Connection']}", PAIRING_BUDGET)
        target = f'button focused "Pair ({device["Address"]})'
        for _ in range(3):
            try:
                refresh_settings(budget)
                tab_to(lambda line: target in line, budget)
                key("ret", budget)
                pending = await_state(lambda state: any(
                    peer["Connection"] == device["Connection"] and peer["Prompt"] == prompt
                    for peer in state["Devices"]),
                    Wait(f"{prompt} activation for connection {device['Connection']}", 30))
                if prompt == "UserPasskeyRequest":
                    await_focus(lambda focus: 'text field focused' in focus, budget)
                else:
                    await_focus(lambda focus: 'button focused "Confirm pairing' in focus,
                                budget)
                return budget, next(peer for peer in pending["Devices"]
                                   if peer["Connection"] == device["Connection"])
            except AssertionError:
                current = state()
                peer = next((entry for entry in current.get("Devices", [])
                             if entry["Address"] == device["Address"] and
                             not entry["LE"] and entry["Connected"]), None)
                if peer is None:
                    peer = connect_peer(device["Address"])
                device.update(peer)
            except TimeoutError:
                if _ == 2:
                    raise
        raise AssertionError("unreachable Settings control: " + target)

    def confirm_pairing(device, screenshot_name):
        target = 'button focused "Confirm pairing'
        for attempt in range(3):
            budget = Wait(f"pair confirmation for connection {device['Connection']}",
                          CONFIRM_BUDGET)
            try:
                if target not in current_focus:
                    tab_to(lambda focus: target in focus, budget)
                screenshot(screenshot_name, budget)
                key("ret", budget)
                await_state(lambda state: any(
                    peer["Connection"] == device["Connection"] and peer["Paired"]
                    for peer in state["Devices"]), budget)
                print(f"PASS: Settings paired connection {device['Connection']} in "
                      f"{time.monotonic() - budget.started:.2f}s", flush=True)
                return
            except (AssertionError, TimeoutError):
                if attempt == 2:
                    raise
                refresh_budget = Wait("Settings refresh before pairing retry", 30)
                tab_to(lambda focus: 'button focused "Refresh"' in focus,
                       refresh_budget)
                key("ret", refresh_budget)

    def wait_launcher_tiles(single):
        # The fixture fixes display size and tile layout. Inspect the icon areas,
        # independent of theme colors, before sending input to the rendered tile.
        shot = args.output.resolve() / "launcher.ppm"
        for _ in Wait("filtered Settings tile" if single else "launcher tiles").poll(
                guest.wait_diagnostics):
            guest.control("screendump", {"filename": str(shot)})
            data = shot.read_bytes()
            header = re.match(rb"P6\s+1024\s+768\s+255\s", data)
            assert header
            pixels = memoryview(data)[header.end():]

            def colors(left):
                return {bytes(pixels[(y * 1024 + x) * 3:(y * 1024 + x) * 3 + 3])
                        for y in range(132, 176, 3) for x in range(left, left + 42, 3)}

            def icon_present(samples):
                values = [sum(color) for color in samples]
                return max(values) - min(values) > 160

            if icon_present(colors(50)) and (len(colors(157)) == 1 if single
                                             else icon_present(colors(157))):
                return
            time.sleep(.25)

    try:
        guest.__init__(args.build.resolve(), args.output.resolve(),
                       cmdline="loglevel=6 bluetooth_vhci ktest_assistive_trace=1",
                       initrd="test-initramfs.cpio",
                       smp=args.smp)
        focus_events = EventStream(guest, FOCUS_TRACE)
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
        guest.call("/system/network", "SetRfkill", {"adapter": adapter, "blocked": True})
        blocked = await_state(lambda s: s["Adapters"][0]["Blocked"])["Adapters"][0]
        assert blocked["Blocked"] and not blocked["Powered"]
        guest.call("/system/network", "SetRfkill", {"adapter": adapter, "blocked": False})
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
        guest.call("/system/bluetooth", "SetConnectable", {
            "Adapter": adapter, "Arguments": True})
        await_state(lambda s: any(
            item["Path"] == adapter and item["Connectable"]
            for item in s["Adapters"]), Wait("Bluetooth connectable after rfkill", 10))
        print("PASS: Bluetooth rfkill unblock and power off/on restore Powered", flush=True)
        guest.call("/system/bluetooth", "StartDiscovery", {"Adapter": adapter})
        discovered = await_state(lambda s: len([d for d in s["Devices"] if d["LE"]]) == 2)
        identities = [d for d in discovered["Devices"] if d["LE"]]
        assert identities[0]["Address"] == identities[1]["Address"]
        assert {d["AddressType"] for d in identities} == {0, 1}

        def peer(address):
            devices = state().get("Devices", [])
            matching = [d for d in devices
                        if d["Address"] == address and not d["LE"]]
            return next((d for d in matching if d["Connected"]),
                        matching[0] if matching else {})

        def connect_peer(address, budget=None):
            wait = budget or Wait(f"connect peer {address}", CONNECT_BUDGET)
            while True:
                try:
                    guest.call("/system/bluetooth", "Connect", {
                        "Adapter": adapter,
                        "Arguments": {"Address": address, "LE": False}},
                        wait)
                    break
                except RuntimeError as error:
                    if "Network is down" not in str(error):
                        raise
                    wait.check()
                    time.sleep(min(0.1, wait.check()))
            await_state(lambda s: any(
                d["Address"] == address and not d["LE"] and d["Connected"]
                for d in s["Devices"]), wait)
            return peer(address)

        def connection_args(device):
            return {"Handle": device["Handle"], "Connection": device["Connection"]}

        def disconnect_peer(device):
            wait = Wait(f"disconnect connection {device['Connection']}", 30)
            guest.call("/system/bluetooth", "Disconnect", {
                "Adapter": adapter, "Arguments": connection_args(device)}, wait)
            await_state(lambda state: not any(
                peer["Connection"] == device["Connection"] and peer["Connected"]
                for peer in state["Devices"]), wait)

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
        guest.command("busctl --timeout 300000 wait /desktop/session Continue")
        guest.call("/desktop/session", "Continue")
        for _ in Wait("desktop shown", 30).poll(guest.wait_diagnostics):
            if '"value":1' in guest.command("busctl --json get /desktop/session DesktopShown || true"):
                break
        guest.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
        assistive_pids = []
        for _ in Wait("managed assistive service starts", 30).poll(
                guest.wait_diagnostics):
            output = guest.command("pidof assistive || true")
            assistive_pids = [
                pid for line in output.splitlines()
                if re.fullmatch(r"[0-9 ]+", line.strip())
                for pid in line.split()
            ]
            if assistive_pids:
                break
            time.sleep(0.05)
        assert assistive_pids, "desktop session did not start the assistive service"
        guest.claim_accessibility()
        output = guest.command(
            f"wc -l < {shlex.quote(FOCUS_TRACE)} 2>/dev/null || true"
        )
        log_lines = [int(line.strip()) for line in output.splitlines()
                     if line.strip().isdigit()]
        focus_events.next_line = (log_lines[-1] if log_lines else 0) + 1
        key("menu")
        wait_launcher_tiles(False)
        for letter in "settings":
            key(letter)
        wait_launcher_tiles(True)
        # The filtered result is the top-left tile on the fixed test display.
        click(70, 166)
        focus_budget = Wait("Settings window keyboard focus", 30)
        for _ in focus_budget.poll(guest.wait_diagnostics):
            if settings_window_active(focus_budget):
                break
        theme = await_focus(lambda line: re.match(
            r'^window (\d+) node \d+ button focused "Theme', line))
        current_focus = theme
        output = guest.command("pidof settings")
        tids = re.search(r"(?m)^(\d+(?:[ \t]+\d+)*)\r?$", output)
        assert tids, output
        settings_pid = None
        for candidate in map(int, tids[1].split()):
            status = guest.command(f"cat /proc/{candidate}/status 2>/dev/null || true")
            if re.search(rf"(?m)^Tgid:[ \t]+{candidate}\r?$", status):
                settings_pid = candidate
                break
        assert settings_pid is not None, output
        assert re.search(r"^Uid:\s+989\s+989\s+989\s+989\s*$", status, re.M), status
        groups = re.search(r"^Groups:([ \t\d]*)\r?$", status, re.M)
        # what settings.desktop asks for: dvfs, backlight, settings, syslog, haptics, bluetooth
        assert groups and set(map(int, groups[1].split())) == {
            995, 996, 1005, 1007, 1016, 10001}, status
        assert re.search(r"^NoNewPrivs:\s+1\s*$", status, re.M)
        caps = {cap: int(value, 16) for cap, value in re.findall(
            r"^Cap(Inh|Prm|Eff|Amb):\s+([0-9a-f]{16})\s*$", status, re.M)}
        net_admin = 1 << 12
        assert caps["Prm"] == caps["Eff"] == net_admin, status
        assert caps["Inh"] in (0, net_admin) and not caps["Amb"], status
        cgroup = guest.command(f"cat /proc/{settings_pid}/cgroup")
        assert re.search(r"^0::/system/desktop-session/0/apps/[1-9]\d*\r?$", cgroup, re.M)
        guest.settings_pid = settings_pid
        assert guest.settings_windows(), "the window manager lists no Settings window"
        screenshot("home.ppm")
        tab_to(lambda line: 'button focused "Bluetooth' in line)
        key("ret")
        await_focus(lambda line: 'button focused "Back' in line)
        screenshot("bluetooth.ppm")

        device = connect_peer("01:02:03:04:05:06")
        budget, prompt = pairing(device, "UserConfirmRequest")
        assert prompt["Value"] == 123456
        confirm_pairing(device, "pairing.ppm")
        guest.command("test ! -e /var/lib/bluetooth/keys")
        disconnect_peer(device)

        device = connect_peer("01:02:03:04:05:07")
        budget, _ = pairing(device, "UserPasskeyRequest")
        budget = Wait(f"passkey entry for connection {device['Connection']}",
                      PAIRING_BUDGET)
        tab_to(lambda line: 'text field focused' in line, budget)
        enter_digits("123", "", budget)
        guest.call("/system/bluetooth", "StopDiscovery", {"Adapter": adapter}, budget)
        guest.call("/system/bluetooth", "StartDiscovery", {"Adapter": adapter}, budget)
        guest.call("/system/bluetooth", "SetConnectable", {
            "Adapter": adapter, "Arguments": True}, budget)
        await_state(lambda state: any(
            entry["Path"] == adapter and entry["Connectable"]
            for entry in state["Adapters"]), budget)
        enter_digits("456", "123", budget)
        tab_to(lambda line: 'button focused "Confirm pairing' in line, budget)
        confirm_pairing(device, "passkey.ppm")
        disconnect_peer(device)
        guest.command("esysctl stop bluetoothd")
        guest.command("bluetoothd-secret-selftest save")
        assert "PASS: Bluetooth real secret save" in guest.history
        def running_pid(unit):
            status = guest.command(f"esysctl status {unit}")
            found = re.search(r"status: running\b[\s\S]*?main-pid: (\d+)", status)
            return int(found[1]) if found else None

        # The restart goes on after esysctl returns, and bootmgrd, which
        # requires confd, goes down and comes back with it.
        before = {unit: running_pid(unit) for unit in ("confd", "bootmgrd")}
        assert all(before.values()), before
        guest.command("esysctl restart confd")
        for _ in Wait("confd and bootmgrd to run anew").poll(guest.wait_diagnostics):
            if all(running_pid(unit) not in (None, before[unit]) for unit in before):
                break
        guest.command("busctl --timeout 300000 wait /system/secrets Open")
        output = guest.command("bluetoothd-secret-selftest restore")
        assert "PASS: Bluetooth real secret restore" in output, output
        guest.command("esysctl restart bluetoothd")
        expected_bonds = {"01:02:03:04:05:06", "01:02:03:04:05:07",
                          "01:02:03:04:05:08"}
        restored = await_state(lambda s: expected_bonds <= {
            d["Address"] for d in s.get("Devices", []) if d["Paired"]})
        assert expected_bonds <= {
            d["Address"] for d in restored["Devices"] if d["Paired"]}
        assert "secret backend is not open" not in guest.history, \
            "a pending secret backend is a startup dependency, not a warning"
        print("PASS: Bluetooth pairing, secret restore, and rfkill", flush=True)
    except Exception:
        if guest.serial:
            try:
                guest.control("screendump", {"filename": str(args.output.resolve() / "failed.ppm")},
                              timeout=5)
                print(guest.command(
                    f"tail -20 {shlex.quote(FOCUS_TRACE)}", timeout=5),
                    flush=True)
                print(guest.command("pidof settings || true; logctl -n 60 || true",
                                    timeout=5), flush=True)
            except Exception:
                pass
        raise
    finally:
        guest.close()


if __name__ == "__main__":
    main()
