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
from test_wait import GuestWaitMixin, Wait, wait_process, wait_thread
from qemu_test_guard import guest_running, watch_guest


SCENE_COUNT = 16
SCENE_KEYS = {
    "index", "name", "valid", "samples", "cpu_percent", "fps",
    "render_us", "flush_us", "total_us", "cpu_us_per_frame",
}


class Desktop(GuestWaitMixin):
    COMMAND_PREFIX = "LVBENCH"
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
        self.process = watch_guest(subprocess.Popen(common + [
            "-no-reboot", "-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
            "-initrd", str(build / "test-initramfs.cpio"), "-append",
            ("loglevel=6 usb_gadget_functions=adb " + cmdline).strip(),
            "-qmp", f"unix:{self.sockets}/qmp,server=on,wait=off",
            "-chardev", f"socket,id=con,path={self.sockets}/con,server=on,wait=off,"
            f"logfile={logs}/serial.log", "-serial", "chardev:con",
        ], stdout=subprocess.DEVNULL, stderr=self.transcript))
        (logs / "qemu.pid").write_text(str(self.process.pid) + "\n")
        self.serial = self.connect("con")
        self.serial.settimeout(0.2)
        self.reader = threading.Thread(target=self.read_console, daemon=True)
        self.reader.start()
        self.open_qmp()
        self.wait_log("login:")
        self.serial.sendall(b"root\n")
        self.wait_log(": / # ")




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



    def desktop(self):
        self.command("busctl --timeout 300000 wait /desktop/session Continue")
        self.command("busctl --json call /desktop/session Continue")
        for _ in Wait('benchmark desktop shown').poll(self.wait_diagnostics):
            result = self.command("busctl --json get /desktop/session DesktopShown")
            if '"value":1' in result:
                self.command("while pidof bootmenu >/dev/null; do sleep 1; done; true")
                return
            time.sleep(0.2)

    def screenshot(self, name):
        path = self.output / name
        self.control("screendump", {"filename": str(path)})
        for _ in Wait(f'QEMU writes screenshot {path}').poll(self.wait_diagnostics):
            if path.exists() and path.stat().st_size:
                return path
            self.check_running()
            time.sleep(0.05)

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
            wait_thread(self.reader, "benchmark console reader stops", self.wait_diagnostics)
        if self.qmp:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
        self.transcript.close()
        shutil.rmtree(self.sockets)

    def poweroff(self):
        self.serial.sendall(b"esysctl poweroff\n")
        wait_process(self.process, "benchmark desktop shutdown completes")
        assert not getattr(self.process, "test_guard_expired", False)
        assert self.process.returncode == 0
        wait_thread(self.reader, "benchmark console EOF", self.wait_diagnostics)
        self.wait_log("reboot: console flush returned")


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
