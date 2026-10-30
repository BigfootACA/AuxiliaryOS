#!/usr/bin/env python3
"""Drive an ACPI-booted guest through its serial console and check the shell."""

import json
from pathlib import Path
import socket
import subprocess
import sys
import time


class Driver:
    def __init__(self, command, out):
        self.out = Path(out)
        self.out.mkdir(parents=True, exist_ok=True)
        self.log = (self.out / "serial.log").open("wb", buffering=0)
        self.transcript = (self.out / "qemu.log").open("wb", buffering=0)
        for name in ("con.sock", "qmp.sock"):
            try:
                (self.out / name).unlink()
            except FileNotFoundError:
                pass
        self.qemu = subprocess.Popen(command, stdout=self.transcript,
                                     stderr=subprocess.STDOUT)
        self.console = self.connect("con.sock")
        self.qmp = self.connect("qmp.sock").makefile("rwb", buffering=0)
        self.qmp.readline()
        self.control("qmp_capabilities")

    def connect(self, name):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if self.qemu.poll() is not None:
                raise RuntimeError(f"QEMU exited {self.qemu.returncode}")
            sock = socket.socket(socket.AF_UNIX)
            try:
                sock.connect(str(self.out / name))
                sock.settimeout(30)
                return sock
            except (FileNotFoundError, ConnectionRefusedError):
                sock.close()
                time.sleep(0.05)
        raise RuntimeError(f"timeout opening {name}")

    def read_until(self, markers, timeout=120):
        if isinstance(markers, bytes):
            markers = (markers,)
        data = bytearray()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.console.settimeout(max(0.05, deadline - time.monotonic()))
            try:
                chunk = self.console.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            self.log.write(chunk)
            data.extend(chunk)
            if any(marker in data for marker in markers):
                return bytes(data)
        raise TimeoutError(f"missing {markers!r}; tail={bytes(data[-2000:])!r}")

    def command(self, command, timeout=120):
        marker = f"__ACPI_SHELL_{time.monotonic_ns()}__"
        self.console.sendall(f"({command}) && echo {marker}:0 || echo {marker}:1\n".encode())
        data = self.read_until((f"\r\n{marker}:0".encode(), f"\n{marker}:0".encode(),
                                f"\r\n{marker}:1".encode(), f"\n{marker}:1".encode()),
                               timeout=timeout)
        text = data.decode(errors="replace")
        line = next(line for line in text.splitlines() if line.startswith(marker + ":"))
        return line.rsplit(":", 1)[1].strip(), text

    def control(self, name, arguments=None):
        request = {"execute": name}
        if arguments is not None:
            request["arguments"] = arguments
        self.qmp.write(json.dumps(request).encode() + b"\n")
        while True:
            response = json.loads(self.qmp.readline())
            if "return" in response or "error" in response:
                return response

    def close(self):
        if self.qemu.poll() is None:
            try:
                self.control("quit")
            except Exception:
                self.qemu.terminate()
        try:
            self.qemu.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.qemu.kill()
            self.qemu.wait()
        self.log.close()
        self.transcript.close()


def main():
    driver = Driver(sys.argv[2:], sys.argv[1])
    try:
        driver.read_until((b"login: ", b": / # "), timeout=180)
        driver.console.sendall(b"root\n")
        driver.read_until(b": / # ", timeout=60)
        checks = [
            "uname -a",
            "cat /proc/cmdline",
            "cat /proc/uptime",
            "cat /proc/interrupts",
            "busctl list",
            "busctl get /kernel/firmware/acpi State",
            "busctl get /kernel/firmware/acpi Tables",
            "busctl get /kernel/firmware/acpi Capabilities",
            "busctl call /kernel/firmware/acpi Describe",
            "busctl call /kernel/firmware/acpi Snapshot '{\"property\":\"Tables\"}'",
            "busctl call /kernel/firmware/acpi ReadTable '{\"signature\":\"DSDT\",\"instance\":1}'",
            "ls -l /sys/firmware/acpi/tables",
            "for f in FACP DSDT APIC GTDT MCFG SPCR; do test -s /sys/firmware/acpi/tables/$f || exit 1; done",
            "cksum /sys/firmware/acpi/tables/FACP /sys/firmware/acpi/tables/DSDT",
            "cat /proc/net/dev",
        ]
        results = []
        for check in checks:
            status, output = driver.command(check)
            results.append((check, status, output))
            print(f"$ {check}\nstatus={status}\n{output}", flush=True)
            if status != "0":
                raise RuntimeError(f"command failed: {check}")

        scratch = "/dev/vda"
        status, listing = driver.command(
            f"test -b {scratch} || mknod {scratch} b 254 0; ls -l {scratch}")
        if status != "0" or scratch not in listing:
            raise RuntimeError(f"scratch virtio block device {scratch} not found")
        checksums = []
        for check in (
            f"dd if={scratch} bs=4096 count=16 2>/dev/null | cksum",
            f"dd if=/dev/zero of={scratch} bs=4096 count=16 conv=fsync",
            f"dd if={scratch} bs=4096 count=16 2>/dev/null | cksum",
        ):
            status, output = driver.command(check, timeout=240)
            results.append((check, status, output))
            print(f"$ {check}\nstatus={status}\n{output}", flush=True)
            if status != "0":
                raise RuntimeError(f"scratch block test failed: {check}")
            for line in output.splitlines():
                fields = line.split()
                if len(fields) == 2 and fields[1] == "65536":
                    checksums.append((fields[0], fields[1]))
        if len(checksums) != 2 or checksums[0] == checksums[1] or checksums[1][0] != "4215202376":
            raise RuntimeError(f"scratch block checksum check failed: {checksums}")
        status, output = driver.command("ping -c 1 -W 2 10.0.2.2")
        print(f"$ ping -c 1 -W 2 10.0.2.2\nstatus={status}\n{output}", flush=True)
        if status != "0":
            raise RuntimeError("virtio network endpoint did not respond")
        status, output = driver.command("echo ACPI-BOOT-SHELL-COMPLETE")
        print(f"$ echo ACPI-BOOT-SHELL-COMPLETE\nstatus={status}\n{output}", flush=True)
        if status != "0" or "ACPI-BOOT-SHELL-COMPLETE" not in output:
            raise RuntimeError("completion marker absent")
    finally:
        driver.close()


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise
