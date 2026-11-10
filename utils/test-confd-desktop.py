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

SUN_PATH_MAX = 108


class Desktop:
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
        self.transcript = (output / "commands.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL", "kvm")
        cpu = os.environ.get("QEMU_CPU", "host" if accel == "kvm" else "cortex-a710")
        common = [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
                  "-cpu", cpu, "-m", str(memory), "-smp", str(smp), "-display", "none",
                  "-device", "virtio-rng-pci", "-device",
                  "virtio-gpu-pci,xres=1024,yres=768", "-device",
                  "virtio-tablet-pci", "-device", "virtio-keyboard-pci"]
        common += list(qemu_args)
        if disk:
            common += ["-drive", f"if=none,file={disk},format=raw,id=config",
                       "-device", "virtio-blk-pci,drive=config"]
        dtb = output / "desktop.dtb"
        import qemu_dtb
        qemu_dtb.dump(common, dtb)
        qmp = self.socket_name("qmp")
        con = self.socket_name("con")
        self.process = subprocess.Popen(common + [
            "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
            "-initrd", str(build / initrd), "-append", cmdline,
            "-qmp", f"unix:{qmp},server=on,wait=off",
            "-chardev", f"socket,id=con,path={con},server=on,wait=off,"
            f"logfile={output}/serial.log", "-serial", "chardev:con"],
            cwd=self.sockets,
            stdout=subprocess.DEVNULL, stderr=self.transcript)
        self.serial = self.connect("con")
        self.serial.settimeout(0.2)
        self.reader = threading.Thread(target=self.read_console, daemon=True)
        self.reader.start()
        self.qmp = self.connect("qmp").makefile("rwb", buffering=0)
        self.qmp.readline()
        self.control("qmp_capabilities")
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
        deadline = time.monotonic() + 30
        try:
            os.chdir(self.sockets)
            while time.monotonic() < deadline:
                sock = socket.socket(socket.AF_UNIX)
                try:
                    sock.connect(name)
                    sock.settimeout(30)
                    return sock
                except (FileNotFoundError, ConnectionRefusedError):
                    sock.close()
                    time.sleep(0.05)
        finally:
            os.fchdir(previous)
            os.close(previous)
        raise TimeoutError(f"QEMU did not open {name}")

    def wait_log(self, text, start=0, timeout=30):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if text in self.history[start:]:
                return
            time.sleep(0.05)
        raise TimeoutError(f"guest did not report {text!r}")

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
        marker = f"__CONFD_{self.sequence}__"
        start = len(self.history)
        separator = " " if command.endswith("&") else "; "
        wire = f"{command}{separator}echo {marker}:$?\n".encode()
        for offset in range(0, len(wire), 8):
            self.serial.sendall(wire[offset:offset + 8])
            time.sleep(0.01)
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
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        output = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for line in output.splitlines():
            if line.startswith('{"status":'):
                return json.loads(line)["value"]
        raise RuntimeError(output)

    def theme(self):
        return self.call("/system/config", "Get", {"path": "/desktop/shell/theme"})

    def click(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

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

    def open_settings(self, theme):
        start = len(self.history)
        self.command("settings >/tmp/confd-settings.log 2>&1 &")
        self.wait_log(f'button focused "Theme {theme}"', start)
        time.sleep(0.5)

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
        self.process.wait(timeout=30)
        assert self.process.returncode == 0
        self.wait_log("Powering off", timeout=2)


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
        guest.click(500, 260)  # Theme, then Light, in the fixed 1024x768 layout.
        guest.click(500, 260)
        assert guest.theme() == "light"
        guest.screenshot("changed", True)
        print("PASS: Settings writes confd; shell, frames and app follow its watch", flush=True)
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
