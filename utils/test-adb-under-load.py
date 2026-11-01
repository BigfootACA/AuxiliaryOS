#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Push and pull a large file through ADB while every vCPU is busy."""

import argparse
import base64
import binascii
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import socket
import struct
import subprocess
import tempfile
import time


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


HERE = Path(__file__).resolve().parent
forward = load_module("adb_forward", HERE / "test-adb-forward.py")
Guest = forward.Guest

PERF_FRAME_BEGIN = "__ADB_UNDER_LOAD_PERF_BEGIN__"
PERF_FRAME_END = "__ADB_UNDER_LOAD_PERF_END__"
ADB_COUNTER_PATH = "/kernel/usb/gadget/adb"
DWC3_COUNTER_ROOT = "/kernel/usb/dwc3/gadget"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def decode_perf_frame(text):
    lines = [line.strip() for line in text.splitlines()]
    starts = [index for index, line in enumerate(lines)
              if line == PERF_FRAME_BEGIN]
    if not starts:
        raise AssertionError("perf export has no begin frame")
    start = starts[-1]
    ends = [index for index in range(start + 1, len(lines))
            if lines[index].startswith(PERF_FRAME_END + " ")]
    if not ends:
        raise AssertionError("perf export has no end frame")
    end = ends[0]
    fields = lines[end].split()
    if len(fields) != 4:
        raise AssertionError(f"perf export has malformed status: {lines[end]}")
    try:
        wc_status, base64_status, encoded_size = map(int, fields[1:])
    except ValueError as error:
        raise AssertionError(f"perf export has non-numeric status: {error}")
    if wc_status:
        raise AssertionError(f"perf wc -c failed with status {wc_status}")
    if base64_status:
        raise AssertionError(f"perf base64 failed with status {base64_status}")
    encoded = "".join(lines[start + 1:end])
    if not encoded:
        raise AssertionError("perf base64 frame is empty")
    try:
        payload = base64.b64decode(encoded, validate=True)
    except (ValueError, binascii.Error) as error:
        raise AssertionError(f"perf export is not valid base64: {error}")
    if not payload:
        raise AssertionError("perf data is empty")
    if len(payload) != encoded_size:
        raise AssertionError(
            f"perf size mismatch: wc -c={encoded_size}, base64={len(payload)}")
    return payload


def export_perf(guest, output, name):
    path = output / f"{name}.perf.txt"
    script = (
        "size=$(wc -c < /tmp/perf.data); wc_status=$?; "
        f"printf '\\n{PERF_FRAME_BEGIN}\\n'; "
        "base64 /tmp/perf.data; base64_status=$?; "
        f"printf '\\n{PERF_FRAME_END} %s %s %s\\n' "
        "\"$wc_status\" \"$base64_status\" \"$size\""
    )
    payload = decode_perf_frame(guest.command(script, timeout=60))
    path.write_bytes(payload)
    print(f"PERF export {path} {len(payload)} bytes", flush=True)
    return len(payload)


def start_perf(guest, target_pid):
    if target_pid <= 1:
        raise AssertionError(f"invalid perf target PID {target_pid}")
    guest.command("rm -f /tmp/perf.data /tmp/perf.pid /tmp/perf.log",
                  timeout=10)
    guest.command(f"perf record -c 100000 -p {target_pid} "
                  "-o /tmp/perf.data >/tmp/perf.log 2>&1 & "
                  "echo $! > /tmp/perf.pid", timeout=15)
    text = guest.command("cat /tmp/perf.pid", timeout=10)
    pids = [int(line.strip()) for line in text.splitlines()
            if re.fullmatch(r"[0-9]+", line.strip())]
    if len(pids) != 1 or pids[0] <= 1 or pids[0] == target_pid:
        raise AssertionError(f"perf returned an invalid PID: {pids}")
    guest.command(f"kill -0 {pids[0]}", timeout=5)
    return pids[0]


def stop_perf(guest, pid, timeout=20):
    if pid <= 1:
        raise AssertionError(f"refusing to kill invalid PID {pid}")
    guest.command(f"kill -INT {pid}", timeout=10)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            guest.command(
                f"test -r /proc/{pid}/stat && "
                f"test \"$(awk '{{print $3}}' /proc/{pid}/stat)\" != Z",
                timeout=5)
        except RuntimeError:
            return
        time.sleep(0.1)
    raise AssertionError(f"perf PID {pid} did not exit")


def json_record(text, kind, what):
    for line in reversed(text.splitlines()):
        line = line.strip()
        if not line or line[0] not in "[{":
            continue
        try:
            record = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(record, kind):
            return record
    raise AssertionError(f"{what}: no JSON {kind.__name__} in output")


def counter_map(text, name):
    record = json_record(text, dict, name)
    if record.get("status", 0):
        raise AssertionError(f"{name}: counter read failed: {record}")
    value = record.get("value")
    if not isinstance(value, dict) or not value:
        raise AssertionError(f"{name}: counter map is empty")
    return value


def collect_counters(guest, cpus):
    adb_entries = json_record(
        guest.command(f"busctl --json list {ADB_COUNTER_PATH}", timeout=15),
        list, "ADB counter listing")
    if not any(entry.get("path") == ADB_COUNTER_PATH and
               entry.get("name") == "Counters" for entry in adb_entries):
        raise AssertionError("ADB Counters property was not discovered")
    counters = {"adb": counter_map(
        guest.command(f"busctl --json get {ADB_COUNTER_PATH} Counters",
                      timeout=15), "ADB Counters")}
    entries = json_record(
        guest.command(f"busctl --json list {DWC3_COUNTER_ROOT}", timeout=15),
        list, "DWC3 counter listing")
    targets = []
    for entry in entries:
        path = entry.get("path")
        if entry.get("name") != "Counters" or not isinstance(path, str):
            continue
        if not path.startswith(DWC3_COUNTER_ROOT + "/"):
            continue
        if entry.get("error"):
            raise AssertionError(f"DWC3 counter {path} is unavailable: {entry}")
        targets.append(path)
    for index, path in enumerate(sorted(set(targets))):
        name = f"dwc3-{index}-{path.rsplit('/', 1)[-1]}"
        counters[name] = counter_map(
            guest.command(f"busctl --json get {path} Counters", timeout=15),
            f"DWC3 Counters {path}")
    print(f"COUNTERS vCPU {cpus}: {json.dumps(counters, sort_keys=True)}",
          flush=True)
    return counters


class Adb:
    def __init__(self, output, port):
        self.port = port
        self.home = output / "adb-home"
        (self.home / ".android").mkdir(parents=True, exist_ok=True)
        self.environment = os.environ.copy()
        self.environment["HOME"] = str(self.home)
        self.environment["ADB_MDNS_AUTO_CONNECT"] = ""
        self.environment["ADB_LIBUSB"] = "0"
        self.key = self.home / ".android" / "adbkey"
        public_key = Path(str(self.key) + ".pub")
        try:
            self.run("keygen", str(self.key))
            if not public_key.exists():
                raise AssertionError(f"{public_key} was not created")
        except (subprocess.SubprocessError, OSError, AssertionError):
            subprocess.run(
                ["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt",
                 "rsa_keygen_bits:2048", "-out", str(self.key)],
                check=True, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            modulus = subprocess.check_output(
                ["openssl", "rsa", "-in", str(self.key), "-noout", "-modulus"],
                stderr=subprocess.DEVNULL)
            number = int(modulus.decode().strip().split("=")[1], 16)
            raw = (struct.pack("<II", 64, -pow(number, -1, 1 << 32) & 0xffffffff) +
                   number.to_bytes(256, "little") +
                   pow(2, 4096, number).to_bytes(256, "little") +
                   struct.pack("<I", 65537))
            public_key.write_bytes(base64.b64encode(raw) + b"\n")
        self.public = public_key.read_text().strip().split()[0]
        self.serial = None

    def run(self, *words, timeout=180):
        executable = os.environ.get("ADB", "adb")
        return subprocess.run([executable, "-P", str(self.port), *words],
                              check=True, text=True, capture_output=True,
                              env=self.environment, timeout=timeout)

    def connect(self, address):
        self.run("start-server")
        self.run("connect", address, timeout=30)
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            devices = self.run("devices").stdout.splitlines()[1:]
            for line in devices:
                fields = line.split()
                if len(fields) == 2 and fields[1] == "device":
                    self.serial = fields[0]
                    return self.serial
            time.sleep(0.1)
        raise AssertionError("ADB device did not come online")

    def command(self, *words, timeout=180):
        return self.run("-s", self.serial, *words, timeout=timeout)

    def stop(self):
        try:
            self.run("kill-server", timeout=10)
        except (subprocess.SubprocessError, OSError):
            pass


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def transfer(adb, source, remote, pulled, timeout):
    started = time.monotonic()
    adb.command("push", str(source), remote, timeout=timeout)
    pushed = time.monotonic()
    adb.command("pull", remote, str(pulled), timeout=timeout)
    finished = time.monotonic()
    return finished - started, pushed - started, finished - pushed


def run_case(build, output, cpus, size, loops, max_seconds, profile,
             no_counters):
    print(f"BOUND {cpus} vCPU: {max_seconds:.0f} s for push and pull",
          flush=True)
    port = free_port()
    server_port = free_port()
    extra = ("-nic", "none", "-netdev",
             f"user,id=adb,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=adb")
    guest = Guest(build, output, qemu_args=extra,
                  cmdline="loglevel=6 usb_gadget_functions=adb",
                  initrd="test-initramfs.cpio", smp=cpus)
    adb = Adb(output, server_port)
    source = output / f"source-{cpus}.bin"
    pulled = output / f"pulled-{cpus}.bin"
    remote = f"/tmp/adb-under-load-{cpus}.bin"
    perf_pid = None
    try:
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        key = shlex.quote(adb.public)
        guest.command(f"mkdir -p /etc/adb; printf '%s\\n' {key} > /etc/adb/adb_keys; "
                      "chmod 600 /etc/adb/adb_keys")
        adb.connect(f"127.0.0.1:{port}")

        if not source.exists():
            source.write_bytes(os.urandom(size))
        expected = sha256(source)
        if loops:
            guest.command(" ".join(["while :; do :; done &"] * loops) + " true",
                          timeout=15)
        adbd_pid = None
        if profile:
            process_output = guest.command("pidof adb-tcp-tx", timeout=10)
            adbd = [line.strip() for line in process_output.splitlines()
                    if line.strip().isdigit()]
            if not adbd:
                raise AssertionError("ADB TCP transmit task is not running")
            adbd_pid = int(adbd[-1])
            perf_pid = start_perf(guest, adbd_pid)
            print(f"PERF ADB start perf pid {perf_pid} "
                  f"tracing adbd pid {adbd_pid}", flush=True)
        elapsed, push_elapsed, pull_elapsed = transfer(
            adb, source, remote, pulled, max_seconds + 30)
        shell = adb.command("shell", f"wc -c < {remote}", timeout=30)
        assert shell.stdout.strip() == str(size), shell.stdout
        assert sha256(pulled) == expected, "pulled data differs from source"
        loaded_rate = size / elapsed / (1024 * 1024)
        push_rate = size / push_elapsed / (1024 * 1024)
        pull_rate = size / pull_elapsed / (1024 * 1024)
        assert elapsed <= max_seconds, (elapsed, max_seconds)
        state = f"{cpus} busy CPUs" if loops else f"{cpus} idle CPUs"
        print(f"PASS ADB push/pull {size} bytes with {state} "
              f"({elapsed:.1f} s, push {push_elapsed:.1f} s / "
              f"{push_rate:.1f} MiB/s, pull {pull_elapsed:.1f} s / "
              f"{pull_rate:.1f} MiB/s, combined {loaded_rate:.1f} MiB/s)",
              flush=True)
        if profile:
            stop_perf(guest, perf_pid)
            perf_pid = None
            exported = export_perf(guest, output, f"adb-adbd-{cpus}")
            print(f"PERF ADB adbd pid {adbd_pid} data {exported} bytes",
                  flush=True)
        if no_counters:
            print(f"COUNTERS vCPU {cpus}: skipped by --no-counters",
                  flush=True)
        else:
            counters = collect_counters(guest, cpus)
            (output / f"counters-{cpus}.json").write_text(
                json.dumps(counters, indent=2, sort_keys=True) + "\n",
                encoding="utf-8")
    finally:
        if perf_pid is not None:
            try:
                stop_perf(guest, perf_pid, timeout=5)
            except (RuntimeError, subprocess.SubprocessError, OSError,
                    AssertionError):
                pass
        adb.stop()
        guest.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path,
                        default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--size", type=int, default=64 * 1024 * 1024)
    parser.add_argument("--smp", default="1,4")
    parser.add_argument("--loops", type=int, default=2,
                        help="busy loops per vCPU; zero leaves the CPUs idle")
    parser.add_argument("--max-seconds", type=float, default=700,
                        help="upper bound for one loaded push and pull; "
                             "the slowest measured base run took 651 s")
    parser.add_argument("--profile", action="store_true",
                        help="record adbd samples during each transfer")
    parser.add_argument("--no-counters", action="store_true",
                        help="explicitly skip counter collection")
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output_parent = Path(os.environ.get("ADB_TEST_OUTPUT", build))
    output = Path(tempfile.mkdtemp(prefix="adb-under-load-", dir=output_parent))
    print("logs:", output, flush=True)
    for cpus in (int(value) for value in args.smp.split(",")):
        run_case(build, output, cpus, args.size, cpus * args.loops,
                 args.max_seconds, args.profile, args.no_counters)


if __name__ == "__main__":
    main()
