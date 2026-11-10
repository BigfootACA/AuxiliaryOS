#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check five DHCP renewals through netctl and QEMU's host DHCP server."""

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import time
from test_wait import GuestWaitMixin, Wait, read_line


class Guest(GuestWaitMixin):
    def wait_diagnostics(self):
        state = super().wait_diagnostics()
        path = self.output / "qemu.log"
        if path.exists():
            state["qemu_log"] = path.read_text(errors="replace")[-2048:]
        return state

    def __init__(self, build, output):
        for name in ("kernel.kern", "initramfs.cpio"):
            artifact = build / name
            if not artifact.is_file() or artifact.stat().st_size == 0:
                raise FileNotFoundError(f"missing test image: {artifact}")
        self.output = output.resolve()
        self.output.mkdir(parents=True, exist_ok=True)
        self.history = bytearray()
        self.sequence = 0
        self.console = socket.socket(socket.AF_UNIX)
        self.console.settimeout(0.2)
        self.log = (self.output / "commands.log").open("wb")
        self.process = None
        self.qmp = None
        self.previous_directory = Path.cwd()
        os.chdir(self.output)
        try:
            accel = os.environ.get("QEMU_ACCEL", "kvm")
            cpu = os.environ.get("QEMU_CPU", "host" if accel == "kvm" else "cortex-a710")
            self.process = subprocess.Popen([
                os.environ.get("QEMU", "qemu-system-aarch64"),
                "-machine", os.environ.get("QEMU_MACHINE", "virt,virtualization=off"),
                "-accel", accel, "-cpu", cpu, "-smp", "2", "-m", "1024",
                "-display", "none", "-no-reboot", "-kernel", str(build / "kernel.kern"),
                "-initrd", str(build / "initramfs.cpio"), "-append",
                "loglevel=6 bootlogo=0 usb_gadget_functions=adb",
                "-netdev", "user,id=net0", "-device", "virtio-net-pci,netdev=net0",
                "-object", "filter-dump,id=cap,netdev=net0,file=dhcp.pcap",
                "-object", "filter-buffer,id=hold,netdev=net0,queue=tx,"
                "interval=600000000,status=off",
                "-qmp", "unix:qmp,server=on,wait=off",
                "-chardev", "socket,id=con,path=con,server=on,wait=off,logfile=serial.log",
                "-serial", "chardev:con"],
                stdout=(self.output / "qemu.log").open("wb"), stderr=subprocess.STDOUT)
            (self.output / "qemu.pid").write_text(str(self.process.pid))
            deadline = time.monotonic() + 30
            while True:
                try:
                    self.console.connect("con")
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    self.check_process()
                    if time.monotonic() >= deadline:
                        raise
                    time.sleep(0.05)
            control = socket.socket(socket.AF_UNIX)
            control.connect("qmp")
            control.settimeout(10)
            self.qmp = control.makefile("rwb", buffering=0)
            control.close()
            self.qmp.readline()
            self.control("qmp_capabilities")
            self.wait(rb"login:", timeout=90)
            self.console.sendall(b"root\n")
            self.wait(rb"/ # ")
            cmdline = self.property("/kernel/boot", "CommandLine")
            assert [arg for arg in cmdline.split() if arg.startswith("usb_gadget_functions=")] == [
                "usb_gadget_functions=adb"]
        except BaseException:
            self.close()
            raise

    def check_process(self):
        status = self.process.poll()
        if status is not None:
            detail = (self.output / "qemu.log").read_text(errors="replace")
            raise RuntimeError(f"QEMU exited with {status}: {detail}")

    def wait(self, pattern, start=0):
        for wait in Wait(f"DHCP console pattern {pattern!r}").poll(self.wait_diagnostics):
            output = bytes(self.history[start:])
            if re.search(pattern, output):
                return output.decode(errors="replace")
            self.check_process()
            try:
                self.console.settimeout(min(0.2, wait.check(self.wait_diagnostics())))
                data = self.console.recv(65536)
                if not data:
                    raise RuntimeError("guest console closed")
                self.history.extend(data)
                self.log.write(data)
                self.log.flush()
                deadline = time.monotonic() + timeout
            except socket.timeout:
                if time.monotonic() >= deadline:
                    break
        raise TimeoutError(bytes(self.history[-4096:]).decode(errors="replace"))

    def command(self, command, timeout=30, expected_status=0):
        self.sequence += 1
        marker = f"__NETCTL_RENEW_{self.sequence}__"
        start = len(self.history)
        self.console.sendall(f"{command}; echo {marker}:$?\n".encode())
        output = self.wait((marker + r":\d+\r?\n").encode(), start, timeout)
        status = re.search(marker + r":(\d+)\r?\n", output)
        if int(status[1]) != expected_status:
            raise RuntimeError(output)
        for line in output.splitlines():
            if line.startswith(("{", "[")):
                try:
                    return json.loads(line)
                except ValueError:
                    pass
        raise RuntimeError("no JSON answer: " + output)

    def property(self, path, name):
        return self.command(f"busctl --json get {shlex.quote(path)} {name}")["value"]

    def control(self, command, arguments=None):
        request = {"execute": command}
        if arguments is not None:
            request["arguments"] = arguments
        try:
            self.qmp.write(json.dumps(request).encode() + b"\n")
            while True:
                line = self.qmp.readline()
                if not line:
                    self.check_process()
                    raise RuntimeError("QMP closed before answering " + command)
                response = json.loads(line)
                if "error" in response:
                    raise RuntimeError(response)
                if "return" in response:
                    return response["return"]
        except OSError:
            self.check_process()
            raise

    def close(self):
        self.console.close()
        if self.qmp is not None:
            self.qmp.close()
        if self.process is not None:
            self.process.terminate()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.log.close()
        os.chdir(self.previous_directory)


def check_cached_lease(guest, connection, link, generation, lease):
    guest.control("qom-set", {"path": "/objects/hold", "property": "status",
                              "value": "on"})
    answer = guest.command(
        f"nettools netctl --json --timeout 300 renew {shlex.quote(connection)}",
        expected_status=6)
    assert answer["error"]["code"] == 110, answer
    path = f"/system/network/Dhcp/Clients/{link}"
    assert guest.property(path, "State")["lease"]["id"] == lease
    operations = guest.property("/system/network/Operations", "Items")["Items"]
    pending = "/system/network/Operations/" + operations[-1]["id"]
    guest.command(f"busctl --json call /system/network/Links/{link} SetLink "
                  "'{\"mtu\":1500}'")
    state = guest.property(pending, "State")
    assert state["state"] == "running", state
    assert guest.property("/system/network", "Generation") == generation
    assert guest.property(path, "State")["lease"]["id"] == lease
    print("PASS: held DHCP replies time out without completing from a cached lease", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve()
    guest = Guest(build, output)
    try:
        for _ in Wait("DHCP becomes online with a default IPv4 connection").poll(guest.wait_diagnostics):
            status = guest.command("nettools netctl --json status")
            if status.get("online4"):
                break
            time.sleep(0.1)
        connection = status["default4"]
        links = guest.command("nettools netctl --json link list")
        link = next(item["id"] for item in links if item["name"] == "eth0")
        path = f"/system/network/Dhcp/Clients/{link}"
        generation = guest.property("/system/network", "Generation")
        lease = guest.property(path, "State")["lease"]["id"]
        results = []
        for index in range(5):
            start = time.monotonic()
            answer = guest.command(
                f"nettools netctl --json --timeout 300000 renew {shlex.quote(connection)}")
            elapsed = (time.monotonic() - start) * 1000
            current = guest.property(path, "State")
            wait = Wait("fresh DHCP lease becomes bound")
            while answer["state"] == "done" and (
                    current["state"] != "bound" or current["lease"]["id"] == lease):
                wait.check({"operation":answer,"client":current,"old_lease":lease,
                            **guest.wait_diagnostics()})
                time.sleep(0.01)
                current = guest.property(path, "State")
            row = dict(index=index + 1, elapsed_ms=round(elapsed, 3),
                       operation=answer, client=current)
            results.append(row)
            (output / "renewals.json").write_text(json.dumps(results, indent=2))
            assert answer["state"] == "done", row
            assert answer["generation"] == generation + 1, row
            assert guest.property("/system/network", "Generation") == generation + 1, row
            assert current["state"] == "bound" and current["lease"]["id"] != lease, row
            generation = answer["generation"]
            lease = current["lease"]["id"]
            print(f"PASS: renew {index + 1}/5 elapsed_ms={elapsed:.3f} "
                  f"generation={generation} lease_id={lease}", flush=True)
        check_cached_lease(guest, connection, link, generation, lease)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
