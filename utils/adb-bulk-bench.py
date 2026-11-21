#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure verified bulk traffic through the existing local adb server."""
import argparse
import concurrent.futures
import hashlib
import io
import json
import os
from pathlib import Path
import re
import secrets
import socket
import struct
import subprocess
import threading
import time

MIB = 1024**2
SYNC = struct.Struct("<4sI")


def exact(stream, length):
    data = stream.read(length)
    if len(data) != length:
        raise EOFError(f"short adb reply ({len(data)}/{length})")
    return data


def service(conn, stream, name):
    request = name.encode()
    conn.sendall(f"{len(request):04x}".encode() + request)
    status = exact(stream, 4)
    if status == b"FAIL":
        raise RuntimeError(exact(stream, int(exact(stream, 4), 16)).decode())
    if status != b"OKAY":
        raise RuntimeError(f"unexpected adb status {status!r}")


class Device:
    def __init__(self, serial, port):
        with socket.create_connection(("127.0.0.1", 5037), timeout=5) as conn:
            with conn.makefile("rb") as stream:
                service(conn, stream, "host:devices-l")
                devices = exact(stream, int(exact(stream, 4), 16)).decode().splitlines()
        rows = [row.split() for row in devices if row.split()[:2] == [serial, "device"]]
        if len(rows) != 1 or "usb:" + port not in rows[0]:
            raise RuntimeError("shared server does not report this USB transport")
        self.transport = next(field.split(":", 1)[1] for field in rows[0]
                              if re.fullmatch(r"transport_id:[0-9]+", field))

    def run(self, name, action):
        # Smart sockets never launch, replace or reconfigure the shared server.
        with socket.create_connection(("127.0.0.1", 5037), timeout=30) as conn:
            with conn.makefile("rb") as stream:
                service(conn, stream, "host:transport-id:" + self.transport)
                service(conn, stream, name)
                return action(conn, stream)

    def command(self, cmd):
        def read(_, stream):
            reply = stream.read(128 * 1024)
            if not reply.endswith(b"\nBENCH_OK\n"):
                raise RuntimeError(f"device command failed: {cmd}: {reply[-512:]!r}")
            return reply[:-10].decode()
        return self.run("exec:" + cmd + " && printf '\\nBENCH_OK\\n'", read)

    def push(self, path, source, size):
        def send(conn, stream):
            destination = (path + ",33152").encode()
            conn.sendall(SYNC.pack(b"SEND", len(destination)) + destination)
            remaining = size
            while remaining:
                block = exact(source, min(65536, remaining))
                conn.sendall(SYNC.pack(b"DATA", len(block)) + block)
                remaining -= len(block)
            conn.sendall(SYNC.pack(b"DONE", int(time.time())))
            tag, n = SYNC.unpack(exact(stream, SYNC.size))
            if tag != b"OKAY" or n:
                raise RuntimeError(f"sync SEND: {tag!r} {exact(stream, min(n, 1024))!r}")
        return self.run("sync:", send)

    def pull(self, path, size, digest):
        def receive(conn, stream):
            name = path.encode()
            conn.sendall(SYNC.pack(b"RECV", len(name)) + name)
            count = 0
            hasher = hashlib.sha256()
            while True:
                tag, n = SYNC.unpack(exact(stream, SYNC.size))
                if tag == b"DONE":
                    break
                if tag != b"DATA" or not 0 < n <= 65536 or count + n > size:
                    raise ValueError(f"invalid sync packet {tag!r} {n}")
                hasher.update(exact(stream, n))
                count += n
            if count != size or hasher.digest() != digest:
                raise ValueError(f"pull integrity error after {count} bytes")
        return self.run("sync:", receive)


def report(phase, **values):
    print(json.dumps(dict(phase=phase, **values)), flush=True)


def rate(phase, size, start):
    elapsed = time.monotonic() - start
    report(phase, bytes=size, seconds=elapsed, gbps=size * 8 / elapsed / 1e9)


def stress(device, directory, data, seconds):
    crc = subprocess.check_output(["cksum"], input=data).split()[:2]
    gate = threading.Barrier(16, timeout=30)
    stop = threading.Event()
    def lane(index):
        count = 0
        try:
            gate.wait()
            while not stop.is_set():
                if index >= 8:
                    path = directory + "/mixed-" + str(index)
                    device.push(path, io.BytesIO(data), len(data))
                    if device.command("cksum " + path).encode().split()[:2] != crc:
                        raise ValueError(f"push lane {index} checksum mismatch")
                    count += len(data)
                else:
                    def check(_, stream):
                        if exact(stream, len(data)) != data or stream.read(1):
                            raise ValueError(f"exec lane {index} data mismatch")
                    device.run("exec:cat " + directory + "/sample", check)
                    count += len(data)
            return count
        except BaseException:
            stop.set()
            raise
    with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
        start = time.monotonic()
        jobs = [pool.submit(lane, index) for index in range(16)]
        try:
            stop.wait(seconds)
        finally:
            stop.set()
        counts = [job.result() for job in jobs]
    if not all(counts):
        raise RuntimeError("one or more lanes made no progress")
    rate("mixed", sum(counts), start)
    elapsed = time.monotonic() - start
    report("lanes", exec_bytes=counts[:8], push_bytes=counts[8:],
           exec_MBps=[n / elapsed / 1e6 for n in counts[:8]])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("serial", help="USB serial on this host")
    parser.add_argument("source", type=Path, help="local 4 GiB test file")
    parser.add_argument("counters", help="active controller path from busctl list /kernel/usb/dwc3/gadget")
    parser.add_argument("--scratch", default="/tmp", help="device scratch with room for the test file")
    args = parser.parse_args()
    for path in (args.scratch, args.counters):
        if not re.fullmatch(r"/[a-zA-Z0-9_./@:-]*", path) or ".." in path.split("/"):
            parser.error("expected an absolute device path")
    size = args.source.stat().st_size
    if size != 4 * 1024**3:
        parser.error("source must be exactly 4 GiB")
    ports = [p.parent for p in Path("/sys/bus/usb/devices").glob("*/serial")
             if p.read_text().strip() == args.serial]
    if len(ports) != 1 or (ports[0] / "speed").read_text().strip() != "10000":
        parser.error("expected one 10000 Mb/s USB device with that serial")
    device = Device(args.serial, ports[0].name)
    directory = args.scratch.rstrip("/") + "/adb-bench-" + secrets.token_hex(8)
    with args.source.open("rb") as source:
        hasher = hashlib.sha256()
        for block in iter(lambda: source.read(MIB), b""):
            hasher.update(block)
        source.seek(0)
        sample = os.urandom(4 * MIB)
        report("input", size=size, sha256=hasher.hexdigest(), usb_port=ports[0].name)
        def snapshot(phase):
            value = device.command("busctl get " + args.counters + " Counters")
            report(phase, controller=value)
            for key in ("iova_bytes", "bounce_bytes", "bulk_in_depth", "bulk_out_depth",
                        "bulk_in_map_failures", "bulk_in_bounces"):
                if key not in value:
                    raise RuntimeError(f"missing controller counter {key}")
        snapshot("before")
        device.command("mkdir " + directory)
        try:
            path = directory + "/large"
            start = time.monotonic()
            device.push(path, source, size)
            rate("push", size, start)
            start = time.monotonic()
            device.pull(path, size, hasher.digest())
            rate("pull", size, start)
            device.command("rm " + path)
            device.push(directory + "/sample", io.BytesIO(sample), len(sample))
            stress(device, directory, sample, 300)
        finally:
            try:
                snapshot("after")
            finally:
                device.command("rm -rf " + directory)


if __name__ == "__main__":
    main()
