#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the framebuffer log QR stream end to end in QEMU."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

from efi_input_qmp import EfiInputQmp


ROOT = Path(__file__).resolve().parent.parent
DECODER = ROOT / "utils/logqr-decode.js"
GUEST_TIMEOUT_S = 300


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
    def __init__(self, args, work, name, cmdline, devices):
        self.work = work
        self.work.mkdir(parents=True, exist_ok=True)
        self.serial = self.work / "serial.log"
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
            "-append", cmdline, "-serial", "file:" + str(self.serial),
            "-qmp", f"unix:{self.qmp_path},server=on,wait=off",
        ]
        stderr = (self.work / "qemu.log").open("w")
        try:
            self.process = subprocess.Popen(
                command, stdout=subprocess.DEVNULL, stderr=stderr,
                start_new_session=True,
            )
        finally:
            stderr.close()
        self.qmp = EfiInputQmp(str(self.qmp_path))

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
                       "logqr self test done: 13300 passed, 0 failed",
                       "Logger buffer IRQ self test passed",
                       "Logger flush IRQ self test passed",
                       "Logger owner IRQ self test passed",
                       "Logger IRQ span self test passed",
                       "Logger backend replay self test passed"):
            check(needle in text, f"selftest missing {needle!r}")
        check("FAIL:" not in text, "selftest reported a failure")
        match = re.search(r"compress self test: ([0-9]+) passed, ([0-9]+) failed", text)
        check(match and match[2] == "0", "compressor selftest failed")
        (work / "result.json").write_text(json.dumps({
            "exit": guest.process.poll(),
            "compress": match.group(0),
            "input": "97 passed, 0 failed",
            "logqr": "13300 passed, 0 failed",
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
    parser.add_argument("--cpu", default=os.environ.get("QEMU_CPU"))
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--auto", action="store_true")
    parser.add_argument("--triple", action="store_true")
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--guest-timeout", type=int, default=GUEST_TIMEOUT_S)
    args = parser.parse_args()
    args.build = args.build.resolve()
    args.output = args.output.resolve()
    if args.cpu is None:
        args.cpu = "host" if args.accel == "kvm" else "cortex-a710"
    if not (args.selftest or args.auto or args.triple):
        args.selftest = args.auto = args.triple = True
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
    print(f"PASS logqr QEMU tests: {args.output}", flush=True)


if __name__ == "__main__":
    main()
