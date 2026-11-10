#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Drive the real Settings pages and services on QEMU desktops."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import threading
import time
from test_wait import GuestWaitMixin, Wait, wait_process, wait_thread
from qemu_test_guard import guest_running, watch_guest


PAGES = [
    ("Wi-Fi", "Wi-Fi", ["Guest network", "WPA2", "WPA3", "-45 dBm", "Disconnect"]),
    ("Performance", "Performance", ["policy0", "performance", "1.80 GHz"]),
    ("Logging", "Logging", ["System log level", "Console log level", "Clear log"]),
    ("Boot entries", "Boot entries",
     ["Rescan boot entries", "Test entry", "Mock boot target"]),
    ("Firmware", "Firmware", ["BIOS vendor", "System vendor", "Table size"]),
    ("Security", "Security", ["Lock screen", "Secret service", "Locked"]),
    ("Storage", "Storage", ["Block device generation"]),
]

KEYS = {"ENTER": "ret", "ESC": "esc", "TAB": "tab", "DOWN": "down", "UP": "up"}
ACCESSIBILITY_LOG = "/accessibility.log"
WINDOW_STATE_FOCUSED = 0x2


def complete_accessibility_snapshot(text, owner_pid):
    claim = None
    windows, nodes = {}, {}
    for line in text.splitlines():
        match = re.fullmatch(r"claimed accessibility owner windows (\d+) generation (\d+)", line)
        if match:
            if claim is not None:
                return False, {"duplicate_claim": line}
            claim = int(match[1])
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
    state = {"claimed_windows": claim, "headers": windows,
             "received_nodes": {window: len(ids) for window, ids in nodes.items()},
             "expected_owner": owner_pid}
    owned = [window for window, info in windows.items() if info["pid"] == owner_pid]
    complete = claim is not None and claim == len(windows) and bool(owned)
    complete = complete and set(nodes).issubset(windows)
    complete = complete and all(info["count"] == len(nodes.get(window, [])) == len(set(nodes.get(window, [])))
                                for window, info in windows.items())
    complete = complete and all(windows[window]["count"] > 0 and windows[window]["generation"] > 0
                                for window in owned)
    return complete, state


class Guest(GuestWaitMixin):
    COMMAND_PREFIX = "SETTINGS"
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
        self.transcript = (output / "serial.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL") or subprocess.check_output(
            [str(Path(__file__).resolve().parent / "qemu-accel.sh"), qemu],
            text=True,
        ).strip()
        cpu = os.environ.get("QEMU_CPU", "host" if accel == "kvm" else "cortex-a710")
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
        while not self.stopping.is_set():
            try:
                data = self.serial.recv(65536)
                if not data:
                    return
                text = data.decode(errors="replace")
                self.history += text
                self.transcript.write(text)
                self.transcript.flush()
            except socket.timeout:
                pass
            except OSError:
                return



    def call(self, path, method, value=None):
        args = "" if value is None else " " + json.dumps(value)
        output = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for line in output.splitlines():
            if line.startswith('{"status":'):
                return json.loads(line)["value"]
        raise RuntimeError(output)

    def get(self, path, name):
        output = self.command(f"busctl --json get {path} {name}")
        for line in output.splitlines():
            if line.startswith('{"status":') or line.startswith('{"version":'):
                return json.loads(line)["value"]
        raise RuntimeError(output)

    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.call("/desktop/session", "Continue")
        for _ in Wait('Settings desktop shown').poll(self.wait_diagnostics):
            result = self.command("busctl --json get /desktop/session DesktopShown")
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
        text = self.command(f"cat {ACCESSIBILITY_LOG} 2>/dev/null || true")
        return [line for line in text.splitlines() if line.startswith("window ")]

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
        pid = self.session_pid()
        self.supervisor_pid = pid
        self.command(f"kill -STOP {pid}")
        self.stop_accessibility()
        self.command(f"rm -f {ACCESSIBILITY_LOG}")
        self.command(f"assistive --print >{ACCESSIBILITY_LOG} 2>&1 &")
        observed = ""
        for _ in Wait("assistive consumer claims accessibility owner").poll(
                lambda: {**self.wait_diagnostics(), "assistive_log": observed[-1024:]}):
            text = self.command(f"cat {ACCESSIBILITY_LOG} 2>/dev/null || true")
            observed = text
            if re.search(r"^claimed accessibility owner windows \d+ generation \d+\r?$", text, re.MULTILINE):
                return
            time.sleep(0.2)

    def stop_accessibility(self):
        output = self.command("pidof assistive || true")
        pids = [pid for line in output.splitlines() if re.fullmatch(r"[0-9 ]+", line)
                for pid in line.split()]
        self.assistive_pids = pids
        for pid in pids:
            self.command(f"kill -KILL {pid} 2>/dev/null || true")
            for _ in Wait(f'assistive PID {pid} exits').poll(self.wait_diagnostics):
                try:
                    output = self.command(f"cat /proc/{pid}/stat")
                except RuntimeError as error:
                    if any(f"/proc/{pid}/stat" in line and "No such file" in line
                           for line in str(error).splitlines()):
                        break
                    raise
                stat = next((line for line in output.splitlines()
                             if line.startswith(pid + " (")), None)
                if stat is not None and stat.rsplit(") ", 1)[1].split()[0] == "Z":
                    break

    def dump(self):
        self.stop_accessibility()
        observed = {}
        for _ in Wait("complete Settings accessibility snapshot").poll(
                lambda: {**self.wait_diagnostics(), "snapshot": observed}):
            try:
                text = self.command("assistive --once --print")
            except RuntimeError as error:
                if "Resource temporarily unavailable" not in str(error) and "TryAgain" not in str(error):
                    raise
                observed = {"retry": str(error)[-512:]}
                continue
            complete, observed = complete_accessibility_snapshot(text, self.settings_pid)
            if complete:
                break
            time.sleep(0.05)
        self.accessibility()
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
        for _ in Wait('window manager List succeeds').poll(self.wait_diagnostics):
            try:
                windows = self.call("/desktop/wm/0", "List")
                break
            except RuntimeError as error:
                if "Error.TryAgain" not in str(error):
                    raise
            time.sleep(0.02)
        return [window for window in windows if pid is None or window.get("pid") == pid]

    def wait_settings_focus(self):
        for _ in Wait('Settings window focused').poll(self.wait_diagnostics):
            if any(window.get("flags", 0) & WINDOW_STATE_FOCUSED
                   for window in self.settings_windows(self.settings_pid)):
                return
            time.sleep(0.05)

    def start_settings(self):
        start = len(self.accessibility_lines())
        output = self.command("settings >/settings.log 2>&1 &")
        match = re.search(r"\[\d+\]\s+(\d+)", output)
        if not match:
            raise RuntimeError(f"settings did not start: {output}")
        self.settings_pid = int(match.group(1))
        try:
            self.wait_settings_focus()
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

    def close(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.stopping.set()
        if self.serial:
            self.serial.close()
        if self.reader:
            wait_thread(self.reader, "Settings console reader stops", self.wait_diagnostics)
        if self.qmp:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
        self.transcript.close()
        shutil.rmtree(self.sockets)


def run_desktop(build, output, width, height, actions):
    output.mkdir(parents=True)
    guest = Guest(build, output, width, height)
    try:
        guest.desktop()
        guest.command("esysctl stop bootmgrd")
        guest.command("settings-selftest mock-owner &")
        guest.wait_log("settings mock owner: ready")
        guest.accessibility()
        for title, label, expected in PAGES:
            tree = guest.settings(label)
            for text in expected:
                assert text in tree, (title, text)
            guest.screenshot(title.lower().replace(" ", "-"))
            guest.stop_settings()
            print(f"PASS: {width}x{height} {title}", flush=True)
        if actions:
            run_actions(guest)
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
        value = guest.get("/kernel/cpufreq/policy0", "Governor")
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
    guest.settings("Logging")
    guest.tab_to("Clear")
    guest.key("ENTER")
    for _ in Wait('Settings action reflected in published state').poll(guest.wait_diagnostics):
        if guest.get("/system/log", "Size") == 0:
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
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "settings-desktop"
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    try:
        run_desktop(build, output / "desktop", 1024, 768, True)
        run_desktop(build, output / "mobile", 480, 800, False)
        print("settings desktop: all checks passed", flush=True)
    finally:
        print(f"artifacts: {output}", flush=True)


if __name__ == "__main__":
    main()
