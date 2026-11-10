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


class Guest:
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
            self.process = subprocess.Popen(common + [
                "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
                "-initrd", str(build / "test-initramfs.cpio"), "-append", "loglevel=6",
                "-qmp", f"unix:{self.sockets}/qmp,server=on,wait=off",
                "-chardev", f"socket,id=con,path={self.sockets}/con,server=on,wait=off,"
                f"logfile={self.output}/qemu-serial.log", "-serial", "chardev:con",
            ], stdout=subprocess.DEVNULL, stderr=self.transcript)
            self.serial = self.connect("con")
            self.serial.settimeout(0.2)
            self.reader = threading.Thread(target=self.read_console, daemon=True)
            self.reader.start()
            self.qmp = self.connect("qmp").makefile("rwb", buffering=0)
            self.qmp.readline()
            self.control("qmp_capabilities")
            self.wait_log("login:", timeout=90)
            self.serial.sendall(b"root\n")
            self.wait_log(": / # ")
            self.command("true")
        except BaseException:
            self.close()
            raise

    def connect(self, name):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if self.process and self.process.poll() is not None:
                self.transcript.flush()
                raise RuntimeError(f"QEMU exited ({self.process.returncode}); see {self.output}/serial.log")
            sock = socket.socket(socket.AF_UNIX)
            try:
                sock.connect(str(self.sockets / name))
                sock.settimeout(30)
                return sock
            except (FileNotFoundError, ConnectionRefusedError):
                sock.close()
                time.sleep(0.05)
        raise TimeoutError(f"QEMU did not open {name}")

    def wait_log(self, text, start=0, timeout=30):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if text in self.history[start:]:
                return
            time.sleep(0.05)
        raise TimeoutError(f"guest did not report {text!r}")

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

    def control(self, command, arguments=None):
        request = {"execute": command}
        if arguments is not None:
            request["arguments"] = arguments
        self.qmp.write(json.dumps(request).encode() + b"\n")
        while True:
            response = json.loads(self.qmp.readline())
            if "error" in response:
                raise RuntimeError(response)
            if "return" in response:
                return response["return"]

    def command(self, command, timeout=30):
        self.sequence += 1
        marker = f"__SETTINGS_{self.sequence}__"
        start = len(self.history)
        separator = " " if command.endswith("&") else "; "
        self.serial.sendall(f"{command}{separator}echo {marker}:$?\n".encode())
        deadline = time.monotonic() + timeout
        pattern = re.compile(marker + r":(\d+)(?=\D)")
        while time.monotonic() < deadline:
            result = self.history[start:]
            match = pattern.search(result)
            if match:
                if int(match[1]):
                    raise RuntimeError(result)
                return result
            time.sleep(0.02)
        raise TimeoutError(f"guest command timed out: {command}")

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
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            result = self.command("busctl --json get /desktop/session DesktopShown")
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)
        raise TimeoutError("desktop did not become visible")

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

    def wait_focus(self, start, timeout=10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            lines = self.accessibility_lines()
            focused = [line for line in lines[start:]
                       if re.search(r' focused(?: [a-z]+)* "', line)]
            if focused:
                return re.search(r' focused(?: [a-z]+)* "([^"]*)"', focused[-1]).group(1)
            time.sleep(0.05)
        raise TimeoutError("no control received keyboard focus")

    def tab_to(self, wanted, limit=40):
        current = self.focus()
        for _ in range(limit):
            if wanted in current:
                return current
            start = len(self.accessibility_lines())
            self.key("TAB")
            current = self.wait_focus(start, timeout=3)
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
        self.command(f"kill -STOP {pid}; killall assistive 2>/dev/null || true; "
                     f"sleep 1; rm -f {ACCESSIBILITY_LOG}")
        self.command(f"assistive --print >{ACCESSIBILITY_LOG} 2>&1 &")
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            text = self.command(f"cat {ACCESSIBILITY_LOG} 2>/dev/null || true")
            if "window " in text:
                return
            time.sleep(0.2)
        raise RuntimeError("assistive did not publish an accessibility tree")

    def dump(self):
        self.accessibility()
        previous = None
        for _ in range(20):
            lines = self.accessibility_lines()
            if lines and lines == previous:
                return "\n".join(lines)
            previous = lines
            time.sleep(0.15)
        return "\n".join(previous or [])

    def session_pid(self):
        for line in reversed(self.command("pidof desktop-session").splitlines()):
            line = line.strip()
            if line.isdigit():
                return int(line)
        raise RuntimeError("desktop-session is not running")

    def stop_settings(self):
        pid = self.settings_pid
        self.command(f"kill -TERM {pid} 2>/dev/null || true")
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if not self.settings_windows(pid):
                self.settings_pid = None
                return
            time.sleep(0.1)
        raise RuntimeError("settings window remained after SIGTERM")

    def settings_windows(self, pid=None):
        deadline = time.monotonic() + 2
        while True:
            try:
                windows = self.call("/desktop/wm/0", "List")
                break
            except RuntimeError as error:
                if "Error.TryAgain" not in str(error) or time.monotonic() >= deadline:
                    raise
            time.sleep(0.02)
        return [window for window in windows if pid is None or window.get("pid") == pid]

    def wait_settings_focus(self, timeout=10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if any(window.get("flags", 0) & WINDOW_STATE_FOCUSED
                   for window in self.settings_windows(self.settings_pid)):
                return
            time.sleep(0.05)
        raise TimeoutError("Settings window did not take keyboard focus")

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
            self.reader.join(timeout=2)
        if self.qmp:
            self.qmp.close()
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
    for _ in range(20):
        lines = guest.accessibility_lines()
        if any(" protected " in line for line in lines):
            break
        time.sleep(0.05)
    else:
        raise AssertionError("password field is not marked protected")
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
    for _ in range(20):
        value = guest.get("/kernel/cpufreq/policy0", "Governor")
        if value == "schedutil":
            break
        time.sleep(0.1)
    else:
        raise AssertionError(value)

    guest.stop_settings()
    guest.settings("Logging")
    guest.tab_to("System log level")
    guest.enter()
    guest.tab_to("Emergency")
    guest.key("ENTER")
    for _ in range(20):
        if guest.get("/system/log", "Level") == 0:
            break
        time.sleep(0.1)
    else:
        raise AssertionError("log owner did not publish the new level")

    guest.stop_settings()
    guest.settings("Logging")
    guest.tab_to("Clear")
    guest.key("ENTER")
    for _ in range(20):
        if guest.get("/system/log", "Size") == 0:
            break
        time.sleep(0.1)
    else:
        raise AssertionError("log owner did not clear its buffer")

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
