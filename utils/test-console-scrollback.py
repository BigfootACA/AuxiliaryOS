#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise kernel console scrollback through virtio input and scanout."""

import argparse
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import time


class Qmp:
    def __init__(self, path):
        self.path = Path(path)
        self.connection = None
        self.buffer = b""
        self.identifier = 0

    def _connect(self):
        if self.connection:
            return
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(0.2)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            try:
                connection.connect(str(self.path))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.02)
        else:
            connection.close()
            raise RuntimeError("QMP socket did not become available")
        self.connection = connection
        greeting = self._message(time.monotonic() + 20)
        if "QMP" not in greeting:
            raise RuntimeError(f"invalid QMP greeting: {greeting}")
        self.command("qmp_capabilities")

    def _message(self, deadline):
        while time.monotonic() < deadline:
            if b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                if line.strip():
                    return json.loads(line)
                continue
            try:
                chunk = self.connection.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise RuntimeError("QMP disconnected")
            self.buffer += chunk
        raise RuntimeError("QMP response timed out")

    def command(self, name, arguments=None):
        self._connect()
        self.identifier += 1
        request = {"execute": name, "id": self.identifier}
        if arguments is not None:
            request["arguments"] = arguments
        self.connection.sendall(json.dumps(request).encode() + b"\r\n")
        while True:
            reply = self._message(time.monotonic() + 20)
            if reply.get("id") != self.identifier:
                continue
            if "error" in reply:
                raise RuntimeError(f"QMP {name}: {reply['error']}")
            return reply.get("return")

    def key(self, key, down):
        self.command("input-send-event", {"events": [{
            "type": "key",
            "data": {"down": down, "key": {"type": "qcode", "data": key}},
        }]})

    def press(self, key):
        self.key(key, True)
        self.key(key, False)

    def hold(self, key, duration):
        self.key(key, True)
        try:
            time.sleep(duration)
        finally:
            self.key(key, False)

    def capture(self, path):
        self.command("screendump", {"filename": str(path), "format": "ppm"})


class Serial:
    def __init__(self, path):
        self.path = Path(path)
        self.connection = None
        self.buffer = bytearray()

    def open(self):
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(0.2)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            try:
                connection.connect(str(self.path))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.02)
        else:
            connection.close()
            raise RuntimeError("serial socket did not become available")
        self.connection = connection

    def send(self, text):
        self.connection.sendall(text.encode() + b"\n")

    def read_until(self, pattern, timeout):
        expression = re.compile(pattern.encode(), re.MULTILINE)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            match = expression.search(bytes(self.buffer))
            if match:
                del self.buffer[:match.end()]
                return match
            try:
                chunk = self.connection.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise RuntimeError("serial console disconnected")
            self.buffer += chunk
        tail = bytes(self.buffer[-4096:]).decode(errors="replace")
        raise RuntimeError(f"serial timeout waiting for {pattern!r}: {tail}")

    def wait_prompt(self, timeout=90):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.send("")
            try:
                return self.read_until(r"^[^\r\n]*: / # $", 1)
            except RuntimeError:
                continue
        raise RuntimeError("kernel shell prompt did not appear")

    def command(self, text, marker, timeout=120):
        expression = re.compile(marker.encode(), re.MULTILINE)
        self.send(text)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            match = expression.search(bytes(self.buffer))
            if match:
                del self.buffer[:match.end()]
                return match
            try:
                chunk = self.connection.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise RuntimeError("serial console disconnected")
            self.buffer += chunk
        raise RuntimeError(f"serial command timed out: {text}")


def read_ppm(path):
    data = Path(path).read_bytes()
    position = 0
    tokens = []
    while len(tokens) < 4:
        while position < len(data) and data[position] in b" \t\r\n":
            position += 1
        if data[position] == ord("#"):
            position = data.index(b"\n", position) + 1
            continue
        end = position
        while end < len(data) and data[end] not in b" \t\r\n":
            end += 1
        tokens.append(data[position:end])
        position = end
    if tokens[0] != b"P6" or tokens[3] != b"255":
        raise RuntimeError(f"unexpected screendump header: {tokens}")
    width, height = int(tokens[1]), int(tokens[2])
    if data[position:position + 2] == b"\r\n":
        position += 2
    else:
        position += 1
    pixels = data[position:]
    if len(pixels) != width * height * 3:
        raise RuntimeError(f"invalid screendump dimensions {width}x{height}")
    return width, height, pixels


def marker_pixels(image):
    width, height, pixels = image
    left = max(0, width - 32 * 8)
    bottom = min(height, 16)
    count = 0
    for y in range(bottom):
        for x in range(left, width):
            offset = (y * width + x) * 3
            red, green, blue = pixels[offset:offset + 3]
            if (min(red, green, blue) > 128 and
                    max(red, green, blue) - min(red, green, blue) < 16):
                count += 1
    return count


def changed_pixels(left, right, box):
    width, height, first = left
    other_width, other_height, second = right
    if (width, height) != (other_width, other_height):
        raise RuntimeError("screendump dimensions changed")
    x0, y0, x1, y1 = box
    count = 0
    for y in range(y0, y1):
        start = (y * width + x0) * 3
        end = (y * width + x1) * 3
        count += sum(a != b for a, b in zip(first[start:end], second[start:end]))
    return count


def capture(monitor, path):
    monitor.capture(path)
    return read_ppm(path)


def wait_marker(monitor, directory, present, timeout):
    deadline = time.monotonic() + timeout
    path = directory / "capture.ppm"
    last = 0
    while time.monotonic() < deadline:
        image = capture(monitor, path)
        last = marker_pixels(image)
        if bool(last) == present:
            return image
        time.sleep(0.05)
    raise RuntimeError(f"scroll marker presence did not become {present} (pixels={last})")


def start_qemu(args, directory):
    dtb = directory / "virt.dtb"
    cpu = "host" if args.accel == "kvm" else "cortex-a710"
    machine = [
        args.qemu, "-machine", args.machine, "-accel", args.accel,
        "-cpu", cpu, "-smp", "4", "-m", "512M",
    ]
    subprocess.run([
        *machine, "-display", "none",
        "-machine", f"dumpdtb={dtb}",
    ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    serial = directory / "serial.sock"
    qmp = directory / "qmp.sock"
    log = directory / "serial.log"
    append = [
        "loglevel=4", "bootlogo=0", "console=ttyS0,115200", "rdinit=/bin/sh",
        "usb_gadget_functions=adb",
    ]
    if sum(item.startswith("usb_gadget_functions=") for item in append) != 1:
        raise RuntimeError("the boot command line must select adb exactly once")
    command = [
        *machine, "-display", "none", "-no-reboot", "-no-shutdown", "-nic", "none",
        "-dtb", str(dtb), "-kernel", str(args.build / "kernel.kern"),
        "-initrd", str(args.build / "test-initramfs.cpio"),
        "-append", " ".join(append),
        "-chardev", f"socket,id=console,path={serial},server=on,wait=off,logfile={log}",
        "-serial", "chardev:console",
        "-qmp", f"unix:{qmp},server=on,wait=off",
        "-vga", "none", "-device", "virtio-gpu-pci,disable-legacy=on,xres=1024,yres=768",
        "-device", "virtio-keyboard-pci", "-device", "virtio-rng-pci,disable-legacy=on",
    ]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                               stderr=subprocess.STDOUT)
    return process, Serial(serial), Qmp(qmp), log


def changed_enough(left, right, box, minimum):
    return changed_pixels(left, right, box) > minimum


def body_box(image):
    return (0, 16, image[0], image[1])


def wait_gui_change(monitor, directory, reference, timeout):
    deadline = time.monotonic() + timeout
    path = directory / "gui-wait.ppm"
    box = (
        reference[0] // 4, reference[1] // 8,
        reference[0] * 3 // 4, reference[1] * 7 // 8,
    )
    while time.monotonic() < deadline:
        image = capture(monitor, path)
        if changed_enough(reference, image, box, 1000):
            return image
        time.sleep(0.1)
    raise RuntimeError("the full-screen GUI layer did not change the scanout")


def wait_stable_change(monitor, directory, reference, timeout):
    deadline = time.monotonic() + timeout
    path = directory / "stable-wait.ppm"
    box = (
        reference[0] // 4, reference[1] // 8,
        reference[0] * 3 // 4, reference[1] * 7 // 8,
    )
    previous = None
    while time.monotonic() < deadline:
        image = capture(monitor, path)
        if (changed_enough(reference, image, box, 1000) and previous is not None and
                not changed_enough(previous, image, (0, 0, image[0], image[1]), 512)):
            return image
        previous = image
        time.sleep(0.15)
    raise RuntimeError("the GUI layer did not disappear and leave a stable console")


def run(args):
    directory = Path(args.output).resolve()
    directory.mkdir(parents=True, exist_ok=True)
    process, serial, monitor, log = start_qemu(args, directory)
    gui_pid = None
    input_pid = None
    try:
        serial.open()
        serial.wait_prompt()
        serial.command(
            'i=0; while [ "$i" -lt 160 ]; do echo "<3>sbt-$i" >/dev/kmsg; i=$((i+1)); done; '
            'm=SB""T_FLOOD_DONE; echo $m',
            "SBT_FLOOD_DONE",
        )
        monitor.press("volumeup")
        wait_marker(monitor, directory, True, 3)
        monitor.press("volumedown")
        wait_marker(monitor, directory, False, 3)
        time.sleep(0.4)
        live = capture(monitor, directory / "live.ppm")
        if marker_pixels(live):
            raise RuntimeError("scroll marker is visible at the live tail")

        monitor.press("volumeup")
        single = wait_marker(monitor, directory, True, 3)
        time.sleep(0.2)
        monitor.capture(directory / "back-single.ppm")
        if not changed_enough(live, single, body_box(live), 0):
            raise RuntimeError("scrolling back did not change the console body")

        monitor.press("volumedown")
        live_again = wait_marker(monitor, directory, False, 3)
        time.sleep(0.4)
        live_again = capture(monitor, directory / "forward.ppm")
        if changed_enough(live, live_again, body_box(live), live[0] * (live[1] - 16) // 100):
            raise RuntimeError("forward scrolling did not return to the live console")

        monitor.hold("volumeup", 1.2)
        held = wait_marker(monitor, directory, True, 3)
        time.sleep(0.2)
        monitor.capture(directory / "back-held.ppm")
        if not changed_enough(single, held, body_box(live), 500):
            raise RuntimeError("holding volume-up did not repeat the page step")

        monitor.hold("volumedown", 2.0)
        wait_marker(monitor, directory, False, 4)
        time.sleep(0.4)
        live_held = capture(monitor, directory / "forward-held.ppm")
        if changed_enough(live, live_held, body_box(live), live[0] * (live[1] - 16) // 100):
            raise RuntimeError("holding volume-down did not return to the live console")

        for _ in range(512):
            monitor.press("volumeup")
        first = wait_marker(monitor, directory, True, 5)
        time.sleep(0.3)
        first = capture(monitor, directory / "first-reference.ppm")
        if not changed_enough(live, first, body_box(live), 500):
            raise RuntimeError("repeated scrolling did not reach older console history")

        for _ in range(512):
            monitor.press("volumedown")
        wait_marker(monitor, directory, False, 5)
        time.sleep(0.4)
        live_before_chord = capture(monitor, directory / "chord-live.ppm")
        if changed_enough(live, live_before_chord, body_box(live),
                          live[0] * (live[1] - 16) // 100):
            raise RuntimeError("repeated forward scrolling did not restore the live tail")

        monitor.press("volumeup")
        wait_marker(monitor, directory, True, 3)
        monitor.key("volumeup", True)
        monitor.key("volumedown", True)
        time.sleep(0.15)
        monitor.key("volumedown", False)
        monitor.key("volumeup", False)
        chord = wait_marker(monitor, directory, True, 3)
        time.sleep(0.3)
        chord = capture(monitor, directory / "chord-first.ppm")
        if changed_enough(first, chord, body_box(live), 256):
            raise RuntimeError("volume-up plus volume-down did not jump to the first line")

        for _ in range(512):
            monitor.press("volumedown")
        wait_marker(monitor, directory, False, 5)
        time.sleep(0.4)

        monitor.press("volumeup")
        wait_marker(monitor, directory, True, 3)
        serial.command('echo "<3>sbt-live-tail" >/dev/kmsg; m=SB""T_LIVE; echo $m',
                       "SBT_LIVE")
        wait_marker(monitor, directory, False, 3)
        time.sleep(0.4)
        monitor.capture(directory / "live-tail.ppm")

        monitor.press("volumeup")
        wait_marker(monitor, directory, True, 3)
        timeout_start = time.monotonic()
        wait_marker(monitor, directory, False, 13)
        elapsed = time.monotonic() - timeout_start
        if elapsed < 9:
            raise RuntimeError(f"scroll timeout returned too early: {elapsed:.1f}s")
        time.sleep(0.4)
        monitor.capture(directory / "timeout.ppm")

        before_gui = capture(monitor, directory / "before-gui.ppm")
        serial.send("sh /usr/bin/console-scrollback-gui-test &")
        pid_match = serial.read_until(
            r"^SB(?:GUI ([0-9]+) ([0-9]+)|INPUT_FAIL ([0-9]+))[ \t]*\r?$", 20
        )
        if pid_match.group(1) is None:
            raise RuntimeError("console-scrollback-input did not become ready")
        gui_pid = int(pid_match.group(1))
        input_pid = int(pid_match.group(2))
        gui = wait_gui_change(monitor, directory, before_gui, 15)
        monitor.capture(directory / "gui.ppm")

        monitor.press("volumeup")
        serial.read_until(r"^SBUSER 0 0[ \t]*\r?$", 20)
        input_pid = None
        with_gui = capture(monitor, directory / "gui-scroll.ppm")
        if marker_pixels(with_gui):
            raise RuntimeError("console scrolled while a GUI layer owned the display")

        after_gui = wait_stable_change(monitor, directory, gui, 10)
        gui_pid = None
        monitor.capture(directory / "gui-gone.ppm")
        if marker_pixels(after_gui):
            raise RuntimeError("console stayed scrolled after the GUI layer disappeared")
        monitor.press("volumeup")
        wait_marker(monitor, directory, True, 3)
        time.sleep(0.2)
        monitor.capture(directory / "gui-return.ppm")
        print("console scrollback QEMU test: passed")
        return 0
    except Exception:
        if log.exists():
            print(log.read_text(errors="replace")[-12000:])
        raise
    finally:
        if input_pid is not None:
            try:
                serial.send(f"kill {input_pid} 2>/dev/null")
            except Exception:
                pass
        if gui_pid is not None:
            try:
                serial.send(f"kill {gui_pid} 2>/dev/null")
            except Exception:
                pass
        try:
            monitor.command("quit")
        except Exception:
            process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--machine", default="virt,virtualization=off")
    parser.add_argument("--accel", choices=("kvm", "tcg"), default="kvm")
    args = parser.parse_args()
    if shutil.which(args.qemu) is None:
        parser.error(f"missing {args.qemu}")
    args.build = args.build.resolve()
    if not (args.build / "kernel.kern").is_file():
        parser.error(f"missing {args.build / 'kernel.kern'}")
    if not (args.build / "test-initramfs.cpio").is_file():
        parser.error(f"missing {args.build / 'test-initramfs.cpio'}")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
