#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise Settings and configuration recovery on a QEMU desktop."""

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import threading
import time
from test_wait import GuestWaitMixin, Wait, wait_process, wait_thread
from qemu_test_guard import guest_running, watch_guest
from qemu_env import capture_guest_cpu, default_guest_cpu

SUN_PATH_MAX = 108
REQUESTED_CPU = capture_guest_cpu()
KEYS = {"TAB": "tab"}
ACCESSIBILITY_LOG = "/run/desktop-session-assistive.log"
WINDOW_STATE_FOCUSED = 0x2
KERNEL_LOG = re.compile(
    r"\[[ \t]*[0-9]+\.[0-9]+\][ \t]+"
    r"(?:TRACE|DEBUG|INFO|NOTICE|WARN|ERROR|CRIT|ALERT|EMERG):"
    r"[^\r\n]*\r?\n"
)


class Desktop(GuestWaitMixin):
    COMMAND_PREFIX = "CONFD"
    COMMAND_FILTER = KERNEL_LOG
    def __init__(self, build, output, disk=None, qemu_args=(), cmdline="loglevel=6",
                 initrd="initramfs.cpio", memory=512, smp=2):
        self.output = output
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
        self.accessibility_cursor = 0
        if not any(word.startswith("usb_gadget_functions=") for word in cmdline.split()):
            cmdline += " usb_gadget_functions=adb"
        assert [word for word in cmdline.split()
                if word.startswith("usb_gadget_functions=")] == ["usb_gadget_functions=adb"]
        self.transcript = (output / "commands.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL", "kvm")
        cpu = default_guest_cpu(accel, REQUESTED_CPU)
        gpu = "virtio-gpu-pci,id=display0,xres=1024,yres=768"
        max_outputs = os.environ.get("QEMU_GPU_MAX_OUTPUTS")
        if max_outputs:
            gpu += f",max_outputs={max_outputs}"
        gpu_devices = max(1, int(os.environ.get("QEMU_GPU_DEVICES", "1")))
        common = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
                  "-cpu", cpu, "-m", str(memory), "-smp", str(smp), "-display", "none",
                  "-device", "virtio-rng-pci", "-device",
                  gpu, "-device",
                  "virtio-tablet-pci", "-device", "virtio-keyboard-pci"]
        for _ in range(1, gpu_devices):
            common += ["-device", f"virtio-gpu-pci,id=display{_},xres=1024,yres=768"]
        common += list(qemu_args)
        if disk:
            common += ["-drive", f"if=none,file={disk},format=raw,id=config",
                       "-device", "virtio-blk-pci,drive=config"]
        dtb = output / "desktop.dtb"
        import qemu_dtb
        qemu_dtb.dump(common, dtb)
        qmp = self.socket_name("qmp")
        con = self.socket_name("con")
        self.process = watch_guest(subprocess.Popen(common + [
            "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
            "-initrd", str(build / initrd), "-append", cmdline,
            "-qmp", f"unix:{qmp},server=on,wait=off",
            "-chardev", f"socket,id=con,path={con},server=on,wait=off,"
            f"logfile={output}/serial.log", "-serial", "chardev:con"],
            cwd=self.sockets,
            stdout=subprocess.DEVNULL, stderr=self.transcript))
        self.serial = self.connect("con")
        self.serial.settimeout(None)
        self.reader = threading.Thread(target=self.read_console, daemon=True)
        self.reader.start()
        self.open_qmp()
        self.wait_log(" login:")
        self.serial.sendall(b"root\n")
        self.wait_log(": / # ")
        self.command("true")

    @staticmethod
    def socket_name(name):
        size = len(os.fsencode(name)) + 1
        if size > SUN_PATH_MAX:
            raise ValueError(
                f"UNIX socket path {name!r} needs {size} bytes, but sun_path "
                f"allows at most {SUN_PATH_MAX} including the terminator")
        return name

    def connect(self, name):
        name = self.socket_name(name)
        previous = os.open(".", os.O_RDONLY | os.O_DIRECTORY)
        wait = Wait(f"QEMU socket {name}")
        try:
            os.chdir(self.sockets)
            for _ in wait.poll(self.wait_diagnostics):
                self.check_running()
                sock = socket.socket(socket.AF_UNIX)
                sock.settimeout(wait.check(self.wait_diagnostics()))
                try:
                    sock.connect(name)
                    return sock
                except (FileNotFoundError, ConnectionRefusedError):
                    sock.close()
                    time.sleep(0.05)
        finally:
            os.fchdir(previous)
            os.close(previous)


    def record(self, data):
        text = data.decode(errors="replace")
        self.history += text
        self.transcript.write(text)
        self.transcript.flush()

    def read_console(self):
        while not self.stopping.is_set():
            try:
                data = self.serial.recv(65536)
                if not data:
                    return
                self.record(data)
            except socket.timeout:
                pass
            except OSError:
                return



    def call(self, path, method, value=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        output = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for line in output.splitlines():
            if line.startswith('{"status":'):
                return json.loads(line)["value"]
        raise RuntimeError(output)

    def theme(self):
        return self.call("/system/config", "Get", {"path": "/desktop/shell/theme"})

    def accessibility_service_lines(self):
        lines = [line for line in self.command(
            f"cat {ACCESSIBILITY_LOG} 2>/dev/null || true"
        ).splitlines() if line]
        for line in self.command(
                "logctl -j -u desktop-session 2>/dev/null || true").splitlines():
            try:
                record = json.loads(line)
            except json.JSONDecodeError:
                continue
            if record.get("comm") == "assistive" and record.get("message"):
                lines.append(record["message"])
        history_lines = [line.strip() for line in self.history.splitlines()
                         if re.match(r"^(?:claimed accessibility owner|window )",
                                     line.strip())]
        return history_lines or lines

    def accessibility_lines(self):
        return [line for line in self.accessibility_service_lines()[self.accessibility_cursor:]
                if line.startswith("window ")]

    def claim_accessibility(self):
        pids = [pid for line in self.command("pidof assistive || true").splitlines()
                if re.fullmatch(r"[0-9 ]+", line) for pid in line.split()]
        if not pids:
            raise RuntimeError("assistive accessibility service is not running")
        pid = int(pids[0])
        if pid != self.assistive_pid:
            self.assistive_pid = pid
            self.accessibility_cursor = 0
            self.command(f"kill -USR1 {pid}")
            for _ in Wait("assistive claims the accessibility owner").poll(
                    self.wait_diagnostics):
                if any(re.fullmatch(r"claimed accessibility owner windows \d+ generation \d+", line)
                       for line in self.accessibility_service_lines()):
                    break
                time.sleep(0.1)
        self.accessibility_cursor = len(self.accessibility_service_lines())

    def key(self, name):
        code = KEYS.get(name, name.lower())
        self.control("input-send-event", {"events": [
            {"type": "key", "data": {"down": True,
             "key": {"type": "qcode", "data": code}}}]})
        time.sleep(0.03)
        self.control("input-send-event", {"events": [
            {"type": "key", "data": {"down": False,
             "key": {"type": "qcode", "data": code}}}]})
        time.sleep(0.25)

    def click(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

    def focus(self):
        lines = [line for line in self.accessibility_lines()
                 if re.search(r' focused(?: [a-z]+)* "', line)]
        if not lines:
            return ""
        return re.search(r' focused(?: [a-z]+)* "([^"]*)"', lines[-1]).group(1)

    def wait_focus(self, start):
        for _ in Wait("new Settings accessibility focus").poll(self.wait_diagnostics):
            focused = [line for line in self.accessibility_lines()[start:]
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
        raise TimeoutError(
            f"Settings focus never reached {wanted!r}; last={current!r}; "
            f"events={self.accessibility_lines()[-12:]!r}"
        )

    def settings_windows(self):
        for _ in Wait("window manager Scene is readable").poll(self.wait_diagnostics):
            output = self.command("busctl --json get /desktop/wm/0 Scene || true")
            for line in output.splitlines():
                if line.startswith('{"version":'):
                    scene = json.loads(line)["value"]
                    return [dict(task, flags=WINDOW_STATE_FOCUSED if task["ref"] == scene["active"] else 0)
                            for task in scene["tasks"] if task["pid"] == self.settings_pid]
            time.sleep(0.02)

    def wait_settings_focus(self):
        for _ in Wait("Settings window focused").poll(self.wait_diagnostics):
            if any(window.get("flags", 0) & WINDOW_STATE_FOCUSED
                   for window in self.settings_windows()):
                return
            time.sleep(0.05)

    def screenshot(self, name, light):
        path = self.output / f"{name}.ppm"
        self.control("screendump", {"filename": str(path)})
        data = path.read_bytes()
        header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
        assert header and int(header[1]) == 1024 and int(header[2]) == 768
        for x, y in [(500, 550), (500, 84), (900, 20), (900, 400)]:
            offset = header.end() + (y * 1024 + x) * 3
            pixel = data[offset:offset + 3]
            assert (min(pixel) > 180) if light else (max(pixel) < 100), (name, x, y, pixel)

    def wait_screenshot(self, name, light):
        for _ in Wait(f"{name} Settings screen").poll(self.wait_diagnostics):
            try:
                self.screenshot(name, light)
                return
            except AssertionError:
                time.sleep(0.1)

    def open_settings(self, theme):
        self.claim_accessibility()
        start = len(self.accessibility_lines())
        output = self.command("settings >/tmp/confd-settings.log 2>&1 &")
        match = re.search(r"\[\d+\]\s+(\d+)", output)
        if not match:
            raise RuntimeError(f"settings did not start: {output}")
        self.settings_pid = int(match.group(1))
        self.wait_settings_focus()
        current = self.wait_focus(start)
        if "Theme" not in current:
            self.tab_to("Theme")
        self.wait_screenshot(f"settings-{theme.lower()}", theme == "Light")

    def stop_settings(self):
        self.command("killall settings")
        for _ in Wait("Settings process exits").poll(self.wait_diagnostics):
            output = self.command("pidof settings 2>/dev/null || true")
            if not any(re.fullmatch(r"[0-9 ]+", line.strip())
                       for line in output.splitlines()):
                return
            time.sleep(0.05)

    def desktop(self, wait_for_continue=True):
        if wait_for_continue:
            self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.call("/desktop/session", "Continue")
        for _ in Wait('configuration desktop shown').poll(self.wait_diagnostics):
            result = self.command("busctl --json get /desktop/session DesktopShown")
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)
        raise TimeoutError("desktop did not become visible")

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
            wait_thread(self.reader, "console reader stops during cleanup", self.wait_diagnostics)
        if self.qmp:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
        self.transcript.close()
        shutil.rmtree(self.sockets)

    def mount_store(self, managed=False):
        start = len(self.history)
        self.command("mkdir -p /data; config_disk=/dev/vda; "
                     "test -b $config_disk || config_disk=/dev/vd")
        if managed:
            self.command("printf '%s\\n' 'name: config-disk' 'type: mount' "
                         "'after: [core]' 'mount:' \"  source: $config_disk\" "
                         "'  target: /data' '  fstype: ext2' "
                         "> /etc/esysmgr/units/config-disk.yaml")
            self.command("esysctl daemon-reload && esysctl start config-disk")
        else:
            self.command("mount -t ext2 $config_disk /data")
        self.wait_log("config: persistent store attached", start)

    def poweroff(self, final_write=False):
        command = "esysctl poweroff\n"
        if final_write:
            command = ('busctl call /system/config Set '
                       "'{\"path\":\"/shutdown/value\",\"value\":42}'; " + command)
        self.serial.sendall(command.encode())
        wait_process(self.process, "configuration desktop shutdown completes")
        assert not getattr(self.process,"test_guard_expired",False)
        assert self.process.returncode == 0
        wait_thread(self.reader, "configuration desktop console EOF", self.wait_diagnostics)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output")
    parser.add_argument("--persistent", action="store_true",
                        help="verify late storage attach, autosave and shutdown flush across a reboot")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "confd-desktop"
    output.mkdir(parents=True, exist_ok=True)
    disk = output / "data.img" if args.persistent else None
    if disk:
        with disk.open("wb") as image:
            image.truncate(32 * 1024 * 1024)
        subprocess.run(["mke2fs", "-q", "-F", "-t", "ext2", "-O", "^dir_index", str(disk)], check=True)
        seed = output / "seed.json"
        seed.write_text('{"desktop":{"shell":{"theme":"dark"}},"late":{"value":19}}\n')
        for command in ["mkdir /auxiliaryos", f"write {seed} /auxiliaryos/config.json"]:
            subprocess.run(["debugfs", "-w", "-R", command, str(disk)], check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    guest = None
    try:
        guest = Desktop.__new__(Desktop)
        guest.__init__(build, output, disk)
        guest.desktop()
        assert guest.theme() == "dark"
        guest.open_settings("Dark")
        guest.screenshot("before", False)
        guest.call("/system/config", "Set", {
            "path": "/desktop/shell/theme", "value": "light"
        })
        guest.call("/system/config", "Set", {
            "path": "/desktop/shell/theme_pack", "value": "material3-light"
        })
        for _ in Wait("confd publishes the Light theme").poll(guest.wait_diagnostics):
            if guest.theme() == "light":
                break
            time.sleep(0.05)
        assert guest.theme() == "light"
        guest.stop_settings()
        guest.open_settings("Light")
        guest.wait_screenshot("changed", True)
        print("PASS: confd updates the theme; shell, frames and app follow its watch", flush=True)
        guest.command("killall settings")
        start = len(guest.history)
        guest.command("esysctl restart desktop-session")
        guest.wait_log("desktop-session: stopped", start)
        guest.wait_log("desktop-session: running", start)
        guest.desktop()
        assert guest.theme() == "light"
        guest.open_settings("Light")
        guest.screenshot("desktop-restarted", True)
        print("PASS: Settings and desktop retain the theme after a desktop restart", flush=True)
        guest.command("killall settings")
        guest.command("test ! -e /etc/auxiliaryos-shell.prefs")
        guest.command("test ! -e /run/confd/config.store")
        if disk:
            guest.mount_store()
            assert guest.theme() == "light"
            assert guest.call("/system/config", "Get", {"path": "/late/value"}) == 19
            time.sleep(1)
            guest.command("test -s /data/auxiliaryos/config.json")
            print("PASS: late attach merges disk values and preserves Settings changes", flush=True)
            guest.command("esysctl stop desktop-session")
            time.sleep(1)
            start = len(guest.history)
            guest.command("esysctl restart confd")
            guest.wait_log("confd: stopped", start)
            guest.wait_log("config: persistent store attached", start)
            assert guest.theme() == "light"
            guest.command("esysctl start desktop-session")
            guest.desktop()
            guest.open_settings("Light")
            guest.screenshot("daemon-restarted", True)
            print("PASS: esysmgr reloads the debounced text store after confd restarts", flush=True)
            guest.poweroff(final_write=True)
            assert "config: flushed persistent store" in guest.history
            guest.close()
            guest = None
            reboot = output / "reboot"
            reboot.mkdir()
            guest = Desktop.__new__(Desktop)
            guest.__init__(build, reboot, disk)
            guest.mount_store(managed=True)
            assert guest.theme() == "light"
            assert guest.call("/system/config", "Get", {"path": "/shutdown/value"}) == 42
            guest.poweroff()
            assert "config-disk: stopped" in guest.history
            assert guest.history.rindex("config: flushed persistent store") < guest.history.rindex("from /data")
            subprocess.run(["e2fsck", "-fn", str(disk)], check=True)
            print("PASS: shutdown flush survives VM reboot; managed storage unmounts after flush", flush=True)
            guest.close()
            guest = None
            seed.write_text("broken\n")
            for command in ["rm /auxiliaryos/config.json", f"write {seed} /auxiliaryos/config.json"]:
                subprocess.run(["debugfs", "-w", "-R", command, str(disk)], check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            recovery = output / "recovery"
            recovery.mkdir()
            guest = Desktop.__new__(Desktop)
            guest.__init__(build, recovery, disk)
            guest.mount_store()
            assert guest.theme() == "dark"
            guest.command("test -s /data/auxiliaryos/config.json.corrupt")
            guest.poweroff()
            subprocess.run(["e2fsck", "-fn", str(disk)], check=True)
            print("PASS: esysmgr preserves a corrupt store and recovers defaults; ext2 is clean", flush=True)
    finally:
        if guest:
            guest.close()
        print(f"artifacts: {output}", flush=True)


if __name__ == "__main__":
    main()
