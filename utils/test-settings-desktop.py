#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Drive the real Settings pages and services on QEMU desktops."""

import argparse
import codecs
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import threading
import time
from test_wait import GuestWaitMixin, Wait, wait_process
from qemu_test_guard import guest_running, watch_guest
from qemu_env import capture_guest_cpu, default_guest_cpu


PAGES = [
    ("Wi-Fi", "Wi-Fi", ["Guest network", "WPA2", "WPA3", "-45 dBm", "Disconnect"]),
    ("Performance", "Performance", ["policy0", "performance", "1.80 GHz"]),
    ("Logging", "Logging", ["System log level", "Console log level"]),
    ("Boot entries", "Boot entries",
     ["Rescan boot entries", "Test entry", "Mock boot target"]),
    ("Firmware", "Firmware", ["BIOS vendor", "System vendor", "Table size"]),
    ("Security", "Security", ["Lock screen", "Secret service", "Ready"]),
    ("Storage", "Storage", ["Block device generation"]),
]

KEYS = {"ENTER": "ret", "ESC": "esc", "TAB": "tab", "DOWN": "down", "UP": "up"}
ACCESSIBILITY_LOG = "/run/desktop-session-assistive.log"
WINDOW_STATE_FOCUSED = 0x2
REQUESTED_CPU = capture_guest_cpu()
SETTINGS_SERVICE_ROOT = "/system/settings-test"
KERNEL_LOG = re.compile(
    r"\[[ \t]*[0-9]+\.[0-9]+\][ \t]+"
    r"(?:TRACE|DEBUG|INFO|NOTICE|WARN|ERROR|CRIT|ALERT|EMERG):"
    r"[^\r\n]*\r?\n"
)


def complete_accessibility_snapshot(text, owner_pid=None, require_claim=True):
    claim = None
    windows, nodes, summaries = {}, {}, {}
    for line in text.splitlines():
        match = re.fullmatch(r"claimed accessibility owner windows (\d+) generation (\d+)", line)
        if match:
            claim = int(match[1])
            windows, nodes, summaries = {}, {}, {}
        match = re.fullmatch(r"window (\d+) pid (-?\d+) nodes (\d+) snapshot (\d+)", line)
        if match:
            window, pid, count, generation = map(int, match.groups())
            if window in windows:
                return False, {"duplicate_window": window}
            windows[window] = {"pid": pid, "count": count, "generation": generation}
        match = re.match(r"window (\d+) node (\d+) ", line)
        if match:
            window, node = map(int, match.groups())
            nodes.setdefault(window, []).append(node)
        match = re.fullmatch(r"window (\d+) tree read nodes (\d+) text (\d+)", line)
        if match:
            window, count, text_length = map(int, match.groups())
            summaries[window] = (count, text_length)
    received = {window: summaries[window][0] if window in summaries else len(nodes.get(window, []))
                for window in windows}
    state = {"claimed_windows": claim, "headers": windows,
             "received_nodes": received, "read_summaries": summaries,
             "expected_owner": owner_pid}
    owned = ([window for window, info in windows.items() if info["pid"] == owner_pid]
             if owner_pid is not None else list(windows))
    complete = (not require_claim or (claim is not None and claim > 0)) and bool(owned)
    complete = complete and set(nodes).issubset(windows)
    complete = complete and any(summaries.get(window, (0, 0))[0] > 0 for window in owned)
    complete = complete and all(info["count"] == received.get(window, 0) and
                                (info["count"] == 0 or window in summaries or
                                 len(nodes.get(window, [])) == len(set(nodes.get(window, []))))
                                for window, info in windows.items())
    complete = complete and all(windows[window]["count"] > 0 and windows[window]["generation"] > 0
                                for window in owned)
    return complete, state


class Guest(GuestWaitMixin):
    COMMAND_PREFIX = "SETTINGS"
    COMMAND_FILTER = KERNEL_LOG
    def __init__(self, build, output, width, height):
        self.build = build
        self.output = output
        self.width = width
        self.height = height
        self.sockets = output / "sockets"
        self.sockets.mkdir()
        self.serial = None
        self.qmp = None
        self.process = None
        self.reader = None
        self.stopping = threading.Event()
        self.sequence = 0
        self.history = ""
        self.settings_pid = None
        self.assistive_pid = None
        self.assistive_claimed = False
        self.assistive_lines = []
        self.accessibility_cursor = 0
        self.transcript = (output / "serial.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL") or subprocess.check_output(
            [str(Path(__file__).resolve().parent / "qemu-accel.sh"), qemu],
            text=True,
        ).strip()
        cpu = default_guest_cpu(accel, REQUESTED_CPU)
        common = [
            qemu, "-machine", "virt,virtualization=off", "-accel", accel,
            "-cpu", cpu, "-m", "512M", "-smp", "2", "-display", "none",
            "-device", "virtio-rng-pci", "-device",
            f"virtio-gpu-pci,xres={width},yres={height}", "-device",
            "virtio-tablet-pci", "-device", "virtio-keyboard-pci",
        ]
        dtb = output / "virt.dtb"
        subprocess.run(common + ["-machine", f"dumpdtb={dtb}"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                       check=True, stderr=subprocess.PIPE)
        try:
            self.process = watch_guest(subprocess.Popen(common + [
                "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
                "-initrd", str(build / "test-initramfs.cpio"), "-append",
                "loglevel=6 usb_gadget_functions=adb",
                "-qmp", f"unix:{self.sockets}/qmp,server=on,wait=off",
                "-chardev", f"socket,id=con,path={self.sockets}/con,server=on,wait=off,"
                f"logfile={self.output}/qemu-serial.log", "-serial", "chardev:con",
            ], stdout=subprocess.DEVNULL, stderr=self.transcript))
            self.serial = self.connect("con")
            self.serial.settimeout(0.2)
            self.reader = threading.Thread(target=self.read_console, daemon=True)
            self.reader.start()
            self.open_qmp()
            self.wait_log("login:")
            self.serial.sendall(b"root\n")
            self.wait_log(": / # ")
            self.command("true")
        except BaseException:
            self.close()
            raise




    def read_console(self):
        # One character can arrive in two reads.
        decoder = codecs.getincrementaldecoder("utf-8")("replace")
        while not self.stopping.is_set():
            try:
                data = self.serial.recv(65536)
                if not data:
                    return
                text = decoder.decode(data)
                self.history += text
                self.transcript.write(text)
                self.transcript.flush()
            except socket.timeout:
                pass
            except OSError:
                return

    def wait_log(self, text):
        for _ in Wait(f"console text {text!r}").poll(self.wait_diagnostics):
            if text in KERNEL_LOG.sub("", self.history):
                return
            self.check_running()
            time.sleep(0.05)

    def start_mock_owner(self):
        self.command("settings-selftest mock-owner &")
        for _ in Wait("Settings mock owner ready").poll(self.wait_diagnostics):
            text = KERNEL_LOG.sub("", self.history)
            if "settings mock owner: ready" in text:
                return
            if "settings mock owner: failed" in text:
                raise RuntimeError(text[-1024:])
            self.check_running()
            time.sleep(0.05)

    def call(self, path, method, value=None):
        args = "" if value is None else " " + json.dumps(value)
        output = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for line in output.splitlines():
            if line.startswith('{"status":'):
                try:
                    return json.loads(line)["value"]
                except json.JSONDecodeError:
                    match = re.match(r'\{"status":-?\d+,"value":(null|true|false|-?\d+)', line)
                    if match:
                        return json.loads(match[1])
        raise RuntimeError(output)

    def get(self, path, name):
        output = self.command(f"busctl --json get {path} {name}")
        for line in output.splitlines():
            if line.startswith('{"status":') or line.startswith('{"version":'):
                try:
                    return json.loads(line)["value"]
                except json.JSONDecodeError:
                    match = re.match(r'\{"(?:status|version)":-?\d+,"value":(null|true|false|-?\d+)', line)
                    if match:
                        return json.loads(match[1])
        raise RuntimeError(output)

    @staticmethod
    def service_path(suffix):
        return SETTINGS_SERVICE_ROOT + suffix

    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.call("/desktop/session", "Continue")
        for _ in Wait('Settings desktop shown').poll(self.wait_diagnostics):
            try:
                result = self.command("busctl --json get /desktop/session DesktopShown")
            except RuntimeError:
                print(self.command("cat /desktop-session.log 2>/dev/null || true; "
                                   "pidof desktop-session assistive window-manager desktop-shell || true"),
                      flush=True)
                raise
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)

    def key(self, name):
        code = KEYS.get(name, name.lower())
        press = {"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": code}}}
        release = {"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": code}}}
        self.control("input-send-event", {"events": [press]})
        time.sleep(0.03)
        self.control("input-send-event", {"events": [release]})
        time.sleep(0.25)

    def type(self, text):
        for character in text:
            self.key(character)

    def accessibility_lines(self):
        return [line for line in self.accessibility_service_lines()[self.accessibility_cursor:]
                if line.startswith("window ")]

    def accessibility_service_lines(self):
        # The numbers tell the log from the echo and the prompt; it only grows, so read what is new.
        self.assistive_lines += re.findall(r"(?m)^\d+:([^\r\n]*)", self.command(
            f"tail -n +{len(self.assistive_lines) + 1} {ACCESSIBILITY_LOG} 2>/dev/null | "
            "grep -n '' || true"
        ))
        lines = list(self.assistive_lines)
        log_lines = []
        for record in self.command(
                "logctl -j -u desktop-session 2>/dev/null || true"
        ).splitlines():
            try:
                record = json.loads(record)
            except json.JSONDecodeError:
                continue
            if record.get("comm") == "assistive" and record.get("message"):
                log_lines.append(record["message"])
        if lines or log_lines:
            return lines + log_lines
        return [line.strip() for line in self.history.splitlines()
                if re.match(r"^(?:claimed accessibility owner|window )", line.strip())]

    def focus(self):
        lines = [line for line in self.accessibility_lines()
                 if re.search(r' focused(?: [a-z]+)* "', line)]
        if not lines:
            return ""
        return re.search(r' focused(?: [a-z]+)* "([^"]*)"', lines[-1]).group(1)

    def wait_focus(self, start):
        for _ in Wait('new accessibility focus announcement').poll(self.wait_diagnostics):
            lines = self.accessibility_lines()
            focused = [line for line in lines[start:]
                       if re.search(r' focused(?: [a-z]+)* "', line)]
            if focused:
                return re.search(r' focused(?: [a-z]+)* "([^"]*)"', focused[-1]).group(1)
            time.sleep(0.05)

    def tab_to(self, wanted, limit=40):
        current = self.focus()
        for _ in range(limit):
            if wanted in current:
                return current
            start = len(self.accessibility_lines())
            self.key("TAB")
            current = self.wait_focus(start)
        raise TimeoutError(f"focus never reached {wanted!r}")

    def enter(self):
        start = len(self.accessibility_lines())
        self.key("ENTER")
        return self.wait_focus(start)

    def screenshot(self, name):
        path = self.output / f"{name}.ppm"
        self.control("screendump", {"filename": str(path)})
        data = path.read_bytes()
        header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
        assert header and int(header[1]) == self.width and int(header[2]) == self.height
        pixels = data[header.end():]
        colors = {pixels[index:index + 3] for index in range(0, len(pixels), 300)}
        assert len(colors) > 12, (name, len(colors))

    def accessibility(self):
        service_pids = [pid for line in self.command("pidof assistive || true").splitlines()
                        if re.fullmatch(r"[0-9 ]+", line)
                        for pid in line.split()]
        service_status = "\n".join(
            self.command(f"cat /proc/{pid}/status 2>/dev/null || true")
            for pid in service_pids
        )
        assert re.search(r"^AuxRole:\taccessibility(?: |$)", service_status, re.MULTILINE), \
            "the assistive service retains its accessibility claim across exec: " + service_status
        self.assistive_pid = int(service_pids[0])
        self.accessibility_cursor = 0
        self.command(f"kill -USR1 {self.assistive_pid}")
        observed = {}
        for _ in Wait("assistive consumer claims accessibility owner").poll(
                lambda: {**self.wait_diagnostics(), "assistive_log": str(observed)[-1024:]}):
            text = "\n".join(self.accessibility_service_lines()[self.accessibility_cursor:])
            observed = text
            if any(re.fullmatch(r"claimed accessibility owner windows \d+ generation \d+", line)
                   for line in text.splitlines()):
                self.assistive_claimed = True
                return
            time.sleep(0.2)

    def stop_accessibility(self):
        output = self.command("pidof assistive || true")
        pids = [pid for line in output.splitlines() if re.fullmatch(r"[0-9 ]+", line)
                for pid in line.split()]
        self.assistive_pids = pids
        return

    def dump(self):
        if self.assistive_pid is None:self.accessibility()
        self.accessibility_cursor = len(self.accessibility_service_lines())
        self.command(f"kill -USR1 {self.assistive_pid}")
        observed = {}
        for _ in Wait("complete Settings accessibility snapshot").poll(
                lambda: {**self.wait_diagnostics(), "snapshot": observed}):
            text = "\n".join(self.accessibility_service_lines()[self.accessibility_cursor:])
            complete, observed = complete_accessibility_snapshot(
                text, self.settings_pid, require_claim=False
            )
            if complete and "\ufffd" not in text:
                break
            if complete:
                observed["replacement_glyph"] = True
            if "duplicate_window" in observed:
                # A window changed under the dump, which then started over; ask for a clean one.
                self.accessibility_cursor = len(self.accessibility_service_lines())
                self.command(f"kill -USR1 {self.assistive_pid}")
            time.sleep(0.05)
        return "\n".join(line for line in text.splitlines() if line.startswith("window "))

    def session_pid(self):
        for line in reversed(self.command("pidof desktop-session").splitlines()):
            line = line.strip()
            if line.isdigit():
                return int(line)
        raise RuntimeError("desktop-session is not running")

    def stop_settings(self):
        pid = self.settings_pid
        self.command(f"kill -TERM {pid} 2>/dev/null || true")
        for _ in Wait(f'Settings PID {pid} windows retire').poll(self.wait_diagnostics):
            if not self.settings_windows(pid):
                self.settings_pid = None
                return
            time.sleep(0.1)

    def settings_windows(self, pid=None):
        if pid is not None:
            live = self.command(f"if kill -0 {pid} 2>/dev/null; then echo SETTINGS_LIVE; fi")
            if not any(line.strip() == "SETTINGS_LIVE" for line in live.splitlines()):
                return []
        scene = self.get("/desktop/wm/0", "Scene")
        return [dict(task, flags=WINDOW_STATE_FOCUSED if task["ref"] == scene["active"] else 0)
                for task in scene["tasks"] if task["application"] == "settings"]

    def wait_settings_focus(self):
        for _ in Wait('Settings window focused').poll(self.wait_diagnostics):
            live = self.command(
                f"if kill -0 {self.settings_pid} 2>/dev/null; then echo SETTINGS_LIVE; fi"
            )
            if not any(line.strip() == "SETTINGS_LIVE" for line in live.splitlines()):
                details = self.command("cat /settings.log 2>/dev/null || true")
                raise RuntimeError(f"Settings exited before focus: {details}")
            if any(window.get("flags", 0) & WINDOW_STATE_FOCUSED
                   for window in self.settings_windows(self.settings_pid)):
                return
            time.sleep(0.05)

    def start_settings(self, wait_for_focus=True):
        start = len(self.accessibility_lines())
        output = self.command(
            f"settings --service-root {SETTINGS_SERVICE_ROOT} >/settings.log 2>&1 &"
        )
        match = re.search(r"\[\d+\]\s+(\d+)", output)
        if not match:
            raise RuntimeError(f"settings did not start: {output}")
        self.settings_pid = int(match.group(1))
        try:
            self.wait_settings_focus()
            if wait_for_focus:
                snapshot = self.dump()
                if not re.search(r' focused(?: [a-z]+)* "', snapshot):
                    self.wait_focus(start)
        except TimeoutError:
            self.screenshot("settings-start-fail")
            print(self.command("cat /settings.log 2>/dev/null; "
                               "pidof desktop-session assistive settings || true"),
                  flush=True)
            raise
        return start

    def open_page(self, label):
        self.start_settings()
        self.tab_to(label)
        self.enter()
        return self.dump()

    def settings(self, label):
        return self.open_page(label)

    def language(self, native, settings_label, page, expected, screenshot):
        self.stop_settings()
        self.settings(settings_label)
        self.tab_to(native)
        self.enter()

        self.stop_settings()
        tree = self.settings(page)
        for text in expected:
            assert text in tree, (native, text)
        self.screenshot(screenshot)
        print(f"PASS: {self.width}x{self.height} {native}", flush=True)


def run_vibration_idle(guest):
    """The open vibration page waits for events; only the window host's own turn a second is left."""
    tree = guest.settings("Vibration test")
    assert "requires the foreground window" not in tree, tree
    count = f"grep ^AuxCtxSwitches: /proc/{guest.settings_pid}/status"
    output = guest.command(f"sleep 3; {count}; sleep 10; {count}")
    counts = [int(value) for value in re.findall(r"(?m)^AuxCtxSwitches:\s+(\d+)", output)]
    # A count that never moved was not the count of a program that has drawn a page.
    assert len(counts) == 2 and counts[0] > 0, output
    wakeups = counts[1] - counts[0]
    print(f"vibration page: {wakeups} wakeups in 10 seconds", flush=True)
    assert wakeups <= 15, wakeups
    guest.stop_settings()


def run_desktop(build, output, width, height, actions):
    output.mkdir(parents=True)
    guest = Guest(build, output, width, height)
    try:
        guest.desktop()
        guest.command("esysctl stop bootmgrd")
        guest.start_mock_owner()
        guest.start_settings(False)
        guest.accessibility()
        guest.stop_settings()
        for title, label, expected in PAGES:
            tree = guest.settings(label)
            for text in expected:
                assert text in tree, (title, text)
            guest.screenshot(title.lower().replace(" ", "-"))
            guest.stop_settings()
            print(f"PASS: {width}x{height} {title}", flush=True)
        if actions:
            run_vibration_idle(guest)
            run_actions(guest)
    finally:
        guest.close()


def run_accessibility_only(build, output):
    output.mkdir(parents=True)
    guest = Guest(build, output, 1024, 768)
    try:
        guest.desktop()
        guest.command("esysctl stop bootmgrd")
        guest.start_mock_owner()
        guest.start_settings(False)
        guest.accessibility()
        tree = guest.dump()
        assert "window " in tree, "R4-1 tree read returned no windows"
        print("R4_1_SERVICE_EXEC_CLAIM_TREE_PASS", flush=True)
    finally:
        guest.close()


def run_actions(guest):
    guest.settings("Wi-Fi")
    guest.tab_to("Scan")
    guest.key("ENTER")
    guest.wait_log("mock wifi: scan")

    guest.stop_settings()
    guest.settings("Wi-Fi")
    guest.tab_to("Disconnect")
    guest.key("ENTER")
    guest.wait_log("mock wifi: disconnect")

    guest.stop_settings()
    guest.settings("Wi-Fi")
    guest.tab_to("Guest network")
    guest.key("ENTER")
    guest.wait_log("mock wifi: connect security=open ssid=13 credential=0")

    guest.stop_settings()
    guest.settings("Wi-Fi")
    guest.tab_to("Home network")
    guest.enter()
    guest.type("password1")
    for _ in Wait('Settings action reflected in published state').poll(guest.wait_diagnostics):
        lines = guest.accessibility_lines()
        if any(" protected " in line for line in lines):
            break
        time.sleep(0.05)
    assert all("password1" not in line for line in lines), lines
    guest.key("ENTER")
    guest.wait_log("mock wifi: connect security=psk ssid=12 credential=9")

    guest.stop_settings()
    guest.settings("Wi-Fi")
    guest.tab_to("WPA3 network")
    guest.enter()
    guest.type("x")
    guest.key("ENTER")
    guest.wait_log("mock wifi: connect security=sae ssid=12 credential=1")

    guest.stop_settings()
    guest.settings("Performance")
    guest.tab_to("policy0")
    guest.enter()
    guest.tab_to("schedutil")
    guest.enter()
    for _ in Wait('Settings action reflected in published state').poll(guest.wait_diagnostics):
        value = guest.get(guest.service_path("/cpufreq/policy0"), "Governor")
        if value == "schedutil":
            break
        time.sleep(0.1)

    guest.stop_settings()
    guest.settings("Logging")
    guest.tab_to("System log level")
    guest.enter()
    guest.tab_to("Emergency")
    guest.key("ENTER")
    for _ in Wait('Settings action reflected in published state').poll(guest.wait_diagnostics):
        if guest.get("/system/log", "Level") == 0:
            break
        time.sleep(0.1)

    guest.stop_settings()
    guest.settings("Boot entries")
    guest.tab_to("Rescan")
    guest.key("ENTER")
    guest.wait_log("mock boot: rescan")

    guest.language("简体中文", "Language", "固件", ["固件", "表大小", "字节"],
                   "zh-cn-firmware")
    guest.language("繁體中文", "语言", "儲存空間", ["儲存空間", "區塊裝置代次"],
                   "zh-tw-storage")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output")
    parser.add_argument("--a11y-only", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "settings-desktop"
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    try:
        if args.a11y_only:
            run_accessibility_only(build, output / "a11y")
        else:
            run_desktop(build, output / "desktop", 1024, 768, True)
            run_desktop(build, output / "mobile", 480, 800, False)
            print("settings desktop: all checks passed", flush=True)
    finally:
        print(f"artifacts: {output}", flush=True)


if __name__ == "__main__":
    main()
