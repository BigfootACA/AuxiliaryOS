#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the framebuffer log QR stream end to end in QEMU."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from qemu_env import capture_guest_cpu, default_guest_cpu

from efi_input_qmp import EfiInputQmp


ROOT = Path(__file__).resolve().parent.parent
DECODER = ROOT / "utils/logqr-decode.js"
GUEST_TIMEOUT_S = 300
REQUESTED_CPU = capture_guest_cpu()


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def read_text(path):
    try:
        return path.read_text(errors="replace")
    except FileNotFoundError:
        return ""


def make_dtb(qemu, accel, cpu, path):
    dump = path.with_suffix(".dump")
    subprocess.run([
        qemu, "-machine", f"virt,virtualization=off,dumpdtb={dump}",
        "-accel", accel, "-cpu", cpu, "-smp", "4",
    ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(path), str(dump)],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


class Guest:
    def __init__(self, args, work, name, cmdline, devices, console=False):
        self.work = work
        self.work.mkdir(parents=True, exist_ok=True)
        self.serial = self.work / "serial.log"
        self.console_path = self.work / "serial.sock"
        self.console = None
        self.console_reader = None
        self.qmp_path = self.work / "qmp.sock"
        self.process = None
        self.qmp = None
        command = [
            "timeout", "-k", "5", str(args.guest_timeout),
            args.qemu, "-machine", "virt,virtualization=off",
            "-accel", args.accel, "-cpu", args.cpu, "-m", "1024",
            "-smp", "4", "-display", "none", "-no-reboot",
            "-device", "virtio-rng-pci",
        ]
        command += devices
        command += [
            "-dtb", str(args.dtb), "-kernel", str(args.build / "kernel.kern"),
            "-initrd", str(args.build / "test-initramfs.cpio"),
            "-append", cmdline,
        ]
        if console:
            command += [
                "-chardev", f"socket,id=console,path={self.console_path},"
                            f"server=on,wait=off,logfile={self.serial}",
                "-serial", "chardev:console",
            ]
        else:
            command += ["-serial", "file:" + str(self.serial)]
        command += ["-qmp", f"unix:{self.qmp_path},server=on,wait=off"]
        stderr = (self.work / "qemu.log").open("w")
        try:
            self.process = subprocess.Popen(
                command, stdout=subprocess.DEVNULL, stderr=stderr,
                start_new_session=True,
            )
        finally:
            stderr.close()
        self.qmp = EfiInputQmp(str(self.qmp_path))

    def attach_console(self):
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(0.2)
        deadline = time.monotonic() + 15
        while True:
            try:
                connection.connect(str(self.console_path))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.monotonic() >= deadline:
                    connection.close()
                    raise RuntimeError("serial socket did not become available")
                time.sleep(0.05)
        self.console = connection
        # The log file already has the text; keep the socket empty so QEMU's
        # blocking serial write never stalls the guest or its main loop.
        self.console_reader = threading.Thread(
            target=self._drain_console, args=(connection,), daemon=True)
        self.console_reader.start()

    @staticmethod
    def _drain_console(connection):
        while True:
            try:
                if not connection.recv(65536):
                    return
            except socket.timeout:
                continue
            except OSError:
                return

    def console_send(self, text):
        self.console.sendall(text.encode() + b"\n")

    def console_login(self, timeout=120):
        self.attach_console()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and "login:" not in read_text(self.serial):
            time.sleep(0.2)
        self.console_send("root")
        self.console_send("")
        while time.monotonic() < deadline:
            if re.search(r": / # $", read_text(self.serial), re.MULTILINE):
                return
            time.sleep(0.2)
        raise TimeoutError("kernel shell prompt did not appear")

    def wait_text(self, pattern, timeout=60):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            text = read_text(self.serial)
            match = re.search(pattern, text)
            if match:
                return match, text
            if self.process.poll() is not None:
                raise RuntimeError(f"QEMU exited while waiting for {pattern!r}")
            time.sleep(0.1)
        raise TimeoutError(f"guest did not report {pattern!r}")

    def shot(self, path):
        self.qmp.command("screendump", {"filename": str(path), "format": "ppm"})
        return path

    def power(self):
        self.qmp.command("input-send-event", {"events": [
            {"type": "key", "data": {"down": True,
                                     "key": {"type": "qcode", "data": "power"}}},
        ]})
        self.qmp.command("input-send-event", {"events": [
            {"type": "key", "data": {"down": False,
                                     "key": {"type": "qcode", "data": "power"}}},
        ]})

    def close(self):
        if self.console:
            try:
                self.console.close()
            except OSError:
                pass
        if self.qmp:
            try:
                self.qmp.command("quit")
            except Exception:
                pass
            self.qmp.close()
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()


def decode_info(text, frames):
    command = ["node", str(DECODER), str(text)] + [str(path) for path in frames]
    result = subprocess.run(command, capture_output=True, text=True)
    lines = [line for line in result.stdout.splitlines() if line.strip()]
    if not lines:
        raise RuntimeError((result.stderr or result.stdout or "decoder produced no output").strip())
    return json.loads(lines[-1])


def decode(text, frames):
    info = decode_info(text, frames)
    if not info.get("ok"):
        raise RuntimeError(f"decoder failed: {json.dumps(info, sort_keys=True)}")
    return info


def ppm_geometry(path):
    data = path.read_bytes()
    at = 0

    def token():
        nonlocal at
        while at < len(data) and chr(data[at]).isspace():
            at += 1
        start = at
        while at < len(data) and not chr(data[at]).isspace():
            at += 1
        return data[start:at].decode("ascii")

    check(token() == "P6", f"{path}: not a binary PPM")
    width, height, maximum = int(token()), int(token()), int(token())
    check(maximum == 255, f"{path}: unsupported PPM")
    at += 1
    return data, at, width, height


def differing_area(first, second):
    left, first_at, width, height = ppm_geometry(first)
    right, second_at, other_width, other_height = ppm_geometry(second)
    check((width, height) == (other_width, other_height), "screen size changed")
    stride = width * 3
    pixels = []
    for y in range(height):
        a = left[first_at + y * stride:first_at + (y + 1) * stride]
        b = right[second_at + y * stride:second_at + (y + 1) * stride]
        if a == b:
            continue
        start = next(i for i in range(stride) if a[i] != b[i])
        end = next(i for i in range(stride - 1, -1, -1) if a[i] != b[i])
        pixels.append((y, start // 3, (end // 3) + 1))
    if not pixels:
        return None
    return (
        min(pixel[1] for pixel in pixels),
        min(pixel[0] for pixel in pixels),
        max(pixel[2] for pixel in pixels),
        max(pixel[0] for pixel in pixels) + 1,
    )


def bright_pixels(path, box, threshold=32):
    """Count pixels above threshold in a PPM rectangle."""
    data, at, width, height = ppm_geometry(path)
    left, top, right, bottom = box
    stride = width * 3
    bright = 0
    for y in range(top, min(bottom, height)):
        row = data[at + y * stride + left * 3:at + y * stride + min(right, width) * 3]
        bright += sum(1 for value in row if value > threshold)
    return bright


def assert_restored(before, after):
    area = differing_area(before, after)
    if area is None:
        return "exact"
    check(area[0] >= 700 and area[1] < 40,
          f"screen not restored: differing area {area}")
    return "clock-only"


def wait_stable(guest, work, timeout=20):
    shots = [work / f"stable-{index}.ppm" for index in range(3)]
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for path in shots:
            guest.shot(path)
            time.sleep(0.6)
        if (differing_area(shots[0], shots[1]) is None and
                differing_area(shots[1], shots[2]) is None):
            shutil.copyfile(shots[2], work / "before.ppm")
            return shots[2]
    raise TimeoutError("screen did not settle")


def run_auto(args, work):
    cmdline = "loglevel=7 bootlogo=0 logqr.auto=2"
    guest = Guest(args, work, "auto", cmdline,
                  ["-device", "ramfb", "-device", "virtio-keyboard-pci"])
    try:
        match, _ = guest.wait_text(r"logqr: session=([0-9a-f]+) payload=(\d+) "
                                   r"compressed=(\d+) crc=([0-9a-f]+) k=(\d+) r=(\d+)")
        frames = work / "frames"
        frames.mkdir()
        for index in range(64):
            guest.shot(frames / f"{index:03d}.ppm")
            time.sleep(0.08)
        text = work / "payload.txt"
        info = decode(text, sorted(frames.iterdir()))
        (work / "decode.json").write_text(json.dumps(info, indent=2) + "\n")
        check(info["session"] == int(match[1], 16), "session id mismatch")
        check(info["source_count"] == int(match[5]), "source count mismatch")
        check(info["block_count"] == int(match[5]) + int(match[6]), "block count mismatch")
        check(info["compressed_size"] == int(match[3]), "compressed size mismatch")
        check(info["total_crc"] == int(match[4], 16), "total CRC mismatch")
        check(info["text_length"] == int(match[2]), "payload length mismatch")
        check(info["text_crc32"] == int(match[4], 16), "decoded CRC mismatch")
        check(info["source_count"] > 1, "payload did not exercise block splitting")
        payload = text.read_text()
        for needle in ("Linux version ", "Command line: ", "logqr.auto=2",
                       "Uptime: ", "Memory: ", "log dropped: ", "last error: "):
            check(needle in payload, f"snapshot lacks {needle!r}")
        check(payload.endswith("\n"), "snapshot is not newline terminated")
        (work / "result.json").write_text(json.dumps({
            "session": match[1], "payload": int(match[2]),
            "compressed": int(match[3]), "crc": match[4],
            "source": int(match[5]), "parity": int(match[6]),
            "images": info["images"], "decoded": info["decoded"],
            "duplicates": info["duplicates"], "text_sha256": info["text_sha256"],
        }, indent=2) + "\n")
        print(f"auto: {info['images']} frames, {info['decoded']} decoded, "
              f"k={info['source_count']} r={info['block_count'] - info['source_count']}, "
              f"CRC {match[4]} ok", flush=True)
    finally:
        guest.close()


def run_triple(args, work):
    cmdline = "loglevel=3"
    guest = Guest(args, work, "triple", cmdline,
                  ["-device", "ramfb", "-device", "virtio-keyboard-pci"])
    try:
        guest.wait_text(r"login:|/ #", timeout=60)
        time.sleep(16)
        before = wait_stable(guest, work)
        single = guest.shot(work / "single.ppm")
        time.sleep(1)
        rest = decode_info(work / "single.txt", [single])
        check(rest["decoded"] == 0, "single POWER press started log transfer")
        for _ in range(3):
            guest.power()
            time.sleep(0.1)
        time.sleep(0.8)
        active = work / "active"
        active.mkdir()
        for index in range(45):
            guest.shot(active / f"{index:03d}.ppm")
            time.sleep(0.08)
        info = decode(work / "active.txt", sorted(active.iterdir()))
        (work / "active.json").write_text(json.dumps(info, indent=2) + "\n")
        check(info["decoded"] > 0, "triple POWER did not show a QR stream")
        for _ in range(3):
            guest.power()
            time.sleep(0.1)
        time.sleep(1)
        after = guest.shot(work / "after.ppm")
        restore = assert_restored(before, after)
        resting = decode_info(work / "after.txt", [after])
        check(resting["decoded"] == 0, "QR stream still visible after exit")
        (work / "result.json").write_text(json.dumps({
            "frames": info["images"], "decoded": info["decoded"],
            "source": info["source_count"], "restore": restore,
        }, indent=2) + "\n")
        print(f"triple: {info['decoded']}/{info['images']} frames decoded, "
              f"screen restore {restore}", flush=True)
    finally:
        guest.close()


def capture_decode(guest, directory, count=40, interval=0.08):
    directory.mkdir()
    for index in range(count):
        guest.shot(directory / f"{index:03d}.ppm")
        time.sleep(interval)
    return decode_info(directory.parent / f"{directory.name}.txt",
                       sorted(directory.iterdir()))


def run_flood(args, work):
    """Continuous log traffic while the boot logo and screen console are live."""
    cmdline = "loglevel=7 logqr.auto=2 usb_gadget_functions=adb"
    guest = Guest(args, work, "flood", cmdline,
                  ["-device", "ramfb", "-device", "virtio-keyboard-pci"], console=True)
    try:
        match, _ = guest.wait_text(
            r"logqr: (?:beacon started )?session=([0-9a-f]+)", 90)
        guest.console_login()
        guest.console_send(
            'i=0; while :; do echo "<3>lqflood-$i continuous kernel log line" '
            '>/dev/kmsg; i=$((i+1)); done &'
        )
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline and "lqflood-" not in read_text(guest.serial):
            time.sleep(0.1)
        check("lqflood-" in read_text(guest.serial), "log traffic did not start")
        during = capture_decode(guest, work / "during")
        (work / "during.json").write_text(json.dumps(during, indent=2) + "\n")
        check(during["decoded"] > 0, "the console flood hid the QR beacon")
        # The boot logo gives up on its own deadline; a claimed display must delay it.
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            if re.search(r"\[\s*(6[5-9]|[7-9][0-9])\.", read_text(guest.serial)):
                break
            time.sleep(0.5)
        after = capture_decode(guest, work / "after")
        (work / "after.json").write_text(json.dumps(after, indent=2) + "\n")
        check(after["ok"], "the console took the screen back under the beacon")
        # The beacon paints its own frame full screen; console text would land
        # in the black margin left of the symbol.
        shots = sorted((work / "after").iterdir())
        edge = max(bright_pixels(path, (0, 0, 128, 16)) for path in shots)
        check(edge == 0, f"console text was drawn over the beacon ({edge} lit pixels)")
        check("no interface took the screen over" not in read_text(guest.serial),
              "the boot logo handed a claimed display back to the console")
        check(not re.search(r"logqr: auto entry failed", read_text(guest.serial)),
              "automatic entry gave up while the console was busy")
        check(re.search(r"INFO: logqr: beacon started session=" + match[1],
                        read_text(guest.serial)) is not None,
              "the sender did not announce the running beacon on the serial line")
        payload = (work / "after.txt").read_text()
        check(payload.startswith("Linux version "), "the snapshot is not the kernel log")
        check("logqr.auto=2" in payload, "the snapshot lost the command line")
        (work / "result.json").write_text(json.dumps({
            "session": match[1],
            "during": {k: during[k] for k in ("images", "decoded", "received")},
            "after": {k: after[k] for k in ("images", "decoded", "received")},
        }, indent=2) + "\n")
        print(f"flood: {during['decoded']}/{during['images']} during, "
              f"{after['decoded']}/{after['images']} after the logo deadline", flush=True)
    finally:
        guest.close()


def run_selftest(args, work):
    cmdline = ("loglevel=6 driver_selftest="
               "compress,input,logqr,log-irq-buffer,log-irq-flush,log-irq-owner,"
               "log-irq-span,log-replay kernel_only_test usb_gadget_functions=adb")
    guest = Guest(args, work, "selftest", cmdline, [])
    try:
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline and guest.process.poll() is None:
            time.sleep(0.2)
        check(guest.process.poll() is not None, "kernel selftest did not exit")
        text = read_text(guest.serial)
        for needle in ("input self test done: 97 passed, 0 failed",
                       "logqr self test done: 13305 passed, 0 failed",
                       "selftest summary: 8 passed, 0 failed"):
            check(needle in text, f"selftest missing {needle!r}")
        for name in ("IRQ buffer", "IRQ flush", "IRQ owner", "IRQ span", "replay"):
            check(re.search(rf"Logger {name} self test: [1-9][0-9]* passed, 0 failed", text),
                  f"selftest missing Logger {name} result")
        check("selftests skipped:" not in text, "selftest was skipped")
        check("FAIL:" not in text, "selftest reported a failure")
        match = re.search(r"compress self test: ([0-9]+) passed, ([0-9]+) failed", text)
        check(match and match[2] == "0", "compressor selftest failed")
        (work / "result.json").write_text(json.dumps({
            "exit": guest.process.poll(),
            "compress": match.group(0),
            "input": "97 passed, 0 failed",
            "logqr": "13305 passed, 0 failed",
            "log_irq": "all passed",
        }, indent=2) + "\n")
        print("selftest: input, logqr and logger IRQ tests passed", flush=True)
    finally:
        guest.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--qemu", default=os.environ.get("QEMU", "qemu-system-aarch64"))
    parser.add_argument("--accel", default=os.environ.get("QEMU_ACCEL", "tcg"))
    parser.add_argument("--cpu", default=REQUESTED_CPU)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--auto", action="store_true")
    parser.add_argument("--triple", action="store_true")
    parser.add_argument("--flood", action="store_true")
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--guest-timeout", type=int, default=GUEST_TIMEOUT_S)
    args = parser.parse_args()
    args.build = args.build.resolve()
    args.output = args.output.resolve()
    if args.cpu is None:
        args.cpu = default_guest_cpu(args.accel)
    if not (args.selftest or args.auto or args.triple or args.flood):
        args.selftest = args.auto = args.triple = args.flood = True
    if args.output.exists():
        if not args.force:
            raise SystemExit(f"{args.output} exists; pass --force to replace it")
        shutil.rmtree(args.output)
    args.output.mkdir(parents=True)
    args.dtb = args.output / "virt.dtb"
    make_dtb(args.qemu, args.accel, args.cpu, args.dtb)
    if args.selftest:
        run_selftest(args, args.output / "selftest")
    if args.auto:
        run_auto(args, args.output / "auto")
    if args.triple:
        run_triple(args, args.output / "triple")
    if args.flood:
        run_flood(args, args.output / "flood")
    print(f"PASS logqr QEMU tests: {args.output}", flush=True)


if __name__ == "__main__":
    main()
