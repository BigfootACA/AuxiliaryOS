#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run every LVGL benchmark scene on a QEMU desktop with both backend modes."""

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


SCENE_COUNT = 16
SCENE_KEYS = {
    "index", "name", "valid", "samples", "cpu_percent", "fps",
    "render_us", "flush_us", "total_us", "cpu_us_per_frame",
}


class Desktop:
    def __init__(self, build, output, *, size=(1024, 768), memory=512, smp=2,
                 extra_args=(), cmdline="", logs=None):
        self.output = output
        self.sockets = output / "sockets"
        shutil.rmtree(self.sockets, ignore_errors=True)
        self.sockets.mkdir()
        self.serial = None
        self.qmp = None
        self.process = None
        self.reader = None
        self.stopping = threading.Event()
        self.sequence = 0
        self.history = ""
        logs = logs or output
        logs.mkdir(parents=True, exist_ok=True)
        self.transcript = (logs / "commands.log").open("w")
        qemu = os.environ.get("QEMU", "qemu-system-aarch64")
        accel = os.environ.get("QEMU_ACCEL") or subprocess.check_output(
            [str(Path(__file__).resolve().parent / "qemu-accel.sh"), qemu],
            text=True,
        ).strip()
        cpu = os.environ.get("QEMU_CPU", "host" if accel == "kvm" else "cortex-a710")
        self.accel = accel
        common = [
            qemu, "-machine", "virt,virtualization=off", "-accel", accel,
            "-cpu", cpu, "-m", str(memory), "-smp", str(smp), "-display", "none",
            "-device", "virtio-rng-pci",
            "-device", f"virtio-gpu-pci,xres={size[0]},yres={size[1]}",
            "-device", "virtio-tablet-pci", "-device", "virtio-keyboard-pci",
        ] + list(extra_args)
        dtb = output / "desktop.dtb"
        subprocess.run(common + ["-machine", f"dumpdtb={dtb}"], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                       check=True, stderr=subprocess.PIPE)
        self.process = subprocess.Popen(common + [
            "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
            "-initrd", str(build / "test-initramfs.cpio"), "-append",
            ("loglevel=6 usb_gadget_functions=adb " + cmdline).strip(),
            "-qmp", f"unix:{self.sockets}/qmp,server=on,wait=off",
            "-chardev", f"socket,id=con,path={self.sockets}/con,server=on,wait=off,"
            f"logfile={logs}/serial.log", "-serial", "chardev:con",
        ], stdout=subprocess.DEVNULL, stderr=self.transcript)
        (logs / "qemu.pid").write_text(str(self.process.pid) + "\n")
        self.serial = self.connect("con")
        self.serial.settimeout(0.2)
        self.reader = threading.Thread(target=self.read_console, daemon=True)
        self.reader.start()
        self.qmp = self.connect("qmp").makefile("rwb", buffering=0)
        self.qmp.readline()
        self.control("qmp_capabilities")
        self.wait_log("login:", timeout=90)
        self.serial.sendall(b"root\n")
        self.wait_log(": / # ", timeout=30)

    def connect(self, name):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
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
        marker = f"__LVBENCH_{self.sequence}__"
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

    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.command("busctl --json call /desktop/session Continue")
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            result = self.command("busctl --json get /desktop/session DesktopShown")
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)
        raise TimeoutError("desktop did not become visible")

    def screenshot(self, name):
        path = self.output / name
        self.control("screendump", {"filename": str(path)})
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if path.exists() and path.stat().st_size:
                return path
            time.sleep(0.05)
        raise TimeoutError(f"QEMU did not write {path}")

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

    def poweroff(self):
        self.serial.sendall(b"esysctl poweroff\n")
        self.process.wait(timeout=30)
        assert self.process.returncode == 0
        self.wait_log("Powering off", timeout=2)


def read_json(desktop, path):
    output = desktop.command(f"cat {path}")
    start = output.find("{")
    if start < 0:
        raise RuntimeError(f"no JSON in guest output: {output}")
    value, _ = json.JSONDecoder().raw_decode(output[start:])
    return value


def check_result(result, requested, count=SCENE_COUNT, repeats=1, first=0, size=None):
    assert result["schema"] == "auxiliaryos-lvgl-benchmark-v1"
    assert result["status"] == "ok"
    assert result["lvgl_version"] == "9.2.2"
    assert result["backend_requested"] == requested
    assert result["backend"] in ("software", "gfx2d")
    assert result["width"] > 0 and result["height"] > 0
    if size:
        assert (result["width"], result["height"]) == size
    assert result["repeats"] == repeats
    assert len(result["scenes"]) == count
    assert [scene["index"] for scene in result["scenes"]] == list(range(first, first + count))
    for scene in result["scenes"]:
        assert set(scene) == SCENE_KEYS
        assert scene["valid"] and scene["samples"] > 0
        assert scene["cpu_percent"] > 0
        assert scene["cpu_us_per_frame"] > 0
        assert scene["fps"] > 0
        assert scene["render_us"] > 0
        assert scene["flush_us"] > 0
        assert scene["total_us"] == scene["render_us"] + scene["flush_us"]
    total = result["total"]
    assert total["elapsed_ms"] > 0
    assert total["cpu_percent"] > 0
    assert total["cpu_us_per_frame"] > 0
    assert total["fps"] > 0
    assert total["render_us"] > 0
    assert total["flush_us"] > 0
    assert total["total_us"] == total["render_us"] + total["flush_us"]
    if requested == "software":
        assert result["backend"] == "software"
    elif result["draw_units"] > 1:
        assert result["backend"] == "gfx2d"
    else:
        assert result["backend"] == "software"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--output", default=None)
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve() if args.output else build / "lvgl-benchmark-qemu"
    output.mkdir(parents=True, exist_ok=True)
    guest = None
    try:
        guest = Desktop.__new__(Desktop)
        guest.__init__(build, output)
        guest.desktop()
        screenshot = guest.screenshot("desktop.ppm")
        print(f"PASS: desktop screenshot {screenshot}", flush=True)
        for requested, value in (("software", "0"), ("gfx2d", "1")):
            path = f"/tmp/lvgl-{requested}.json"
            log = f"/tmp/lvgl-{requested}.log"
            guest.command(f"rm -f {path} {log}")
            guest.command(
                f"AUX_LV_GFX2D={value} /usr/bin/lvgl-benchmark --json {path} "
                f">{log} 2>&1",
                timeout=180,
            )
            result = read_json(guest, path)
            check_result(result, requested, size=(1024, 768))
            guest.command(f"grep -q 'All scenes avg.' {log}")
            print(
                f"PASS: {requested} requested, {result['backend']} active, "
                f"{len(result['scenes'])} scenes, {result['total']['elapsed_ms']} ms",
                flush=True,
            )
        path = "/tmp/lvgl-window.json"
        log = "/tmp/lvgl-window.log"
        guest.command(f"rm -f {path} {log}")
        guest.command(
            f"AUX_LV_GFX2D=0 /usr/bin/lvgl-benchmark --window --scene 0 --repeat 2 "
            f"--json {path} >{log} 2>&1",
            timeout=180,
        )
        result = read_json(guest, path)
        check_result(result, "software", count=1, repeats=2)
        guest.command(f"grep -q 'All scenes avg.' {log}")
        print(
            f"PASS: windowed scene {result['scenes'][0]['index']}, "
            f"{result['repeats']} repetitions, {result['total']['elapsed_ms']} ms",
            flush=True,
        )
        guest.poweroff()
    finally:
        if guest:
            guest.close()
        print(f"artifacts: {output}", flush=True)


if __name__ == "__main__":
    main()
