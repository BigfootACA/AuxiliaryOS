#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Push and pull a large file through ADB while every vCPU is busy."""

import argparse
import hashlib
import importlib.util
import os
from pathlib import Path
import shlex
import socket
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


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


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
        self.run("keygen", str(self.key))
        self.public = Path(str(self.key) + ".pub").read_text().strip()
        self.serial = None

    def run(self, *words, timeout=180):
        return subprocess.run(["adb", "-P", str(self.port), *words],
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


def transfer(adb, source, remote, pulled):
    started = time.monotonic()
    adb.command("push", str(source), remote, timeout=300)
    adb.command("pull", remote, str(pulled), timeout=300)
    return time.monotonic() - started


def run_case(build, output, cpus, size, loops, max_seconds):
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
        elapsed = transfer(adb, source, remote, pulled)
        shell = adb.command("shell", f"wc -c < {remote}", timeout=30)
        assert shell.stdout.strip() == str(size), shell.stdout
        assert sha256(pulled) == expected, "pulled data differs from source"
        loaded_rate = size / elapsed / (1024 * 1024)
        assert elapsed <= max_seconds, (elapsed, max_seconds)
        state = f"{cpus} busy CPUs" if loops else f"{cpus} idle CPUs"
        print(f"PASS ADB push/pull {size} bytes with {state} "
              f"({elapsed:.1f} s, {loaded_rate:.1f} MiB/s)",
              flush=True)
    finally:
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
    parser.add_argument("--max-seconds", type=float, default=180,
                        help="upper bound for one loaded push and pull")
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="adb-under-load-", dir=build))
    print("logs:", output, flush=True)
    for cpus in (int(value) for value in args.smp.split(",")):
        run_case(build, output, cpus, args.size, cpus * args.loops,
                 args.max_seconds)


if __name__ == "__main__":
    main()
