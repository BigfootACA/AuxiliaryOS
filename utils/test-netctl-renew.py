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
from qemu_test_guard import guest_running, watch_guest
from qemu_env import capture_guest_cpu, default_guest_cpu


CONSOLE_RECORD = re.compile(
    rb"\[\s*\d+\.\d+\]\s+"
    rb"(?:EMERG|ALERT|CRIT|ERROR|WARN|NOTICE|INFO|DEBUG|VERB):"
    rb"\s*[^\r\n]*(?:\r?\n)?")
SERIAL_CHUNK = 16


class Guest(GuestWaitMixin):
    def wait_diagnostics(self):
        state = super().wait_diagnostics()
        path = self.output / "qemu.log"
        if path.exists():
            state["qemu_log"] = path.read_text(errors="replace")[-2048:]
        return state

    def __init__(self, build, output, net_args=None, pass_fds=()):
        for name in ("kernel.kern", "initramfs.cpio"):
            artifact = build / name
            if not artifact.is_file() or artifact.stat().st_size == 0:
                raise FileNotFoundError(f"missing test image: {artifact}")
        self.output = output.resolve()
        requested_cpu = capture_guest_cpu()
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
            cpu = default_guest_cpu(accel, requested_cpu)
            if net_args is None:
                net_args = [
                    "-netdev", "user,id=net0", "-device", "virtio-net-pci,netdev=net0",
                    "-object", "filter-dump,id=cap,netdev=net0,file=dhcp.pcap",
                    "-object", "filter-buffer,id=hold,netdev=net0,queue=tx,"
                    "interval=600000000,status=off",
                ]
            self.process = watch_guest(subprocess.Popen([
                os.environ.get("QEMU", "qemu-system-aarch64"),
                "-machine", os.environ.get("QEMU_MACHINE", "virt,virtualization=off"),
                "-accel", accel, "-cpu", cpu, "-smp", "2", "-m", "1024",
                "-display", "none", "-no-reboot", "-kernel", str(build / "kernel.kern"),
                "-initrd", str(build / "initramfs.cpio"), "-append",
                "loglevel=6 bootlogo=0 usb_gadget_functions=adb",
                *net_args,
                "-qmp", "unix:qmp,server=on,wait=off",
                "-chardev", "socket,id=con,path=con,server=on,wait=off,logfile=serial.log",
                "-serial", "chardev:con"],
                pass_fds=pass_fds, stdout=(self.output / "qemu.log").open("wb"),
                stderr=subprocess.STDOUT))
            (self.output / "qemu.pid").write_text(str(self.process.pid))
            for wait in Wait("DHCP guest console socket opens").poll(self.wait_diagnostics):
                try:
                    self.console.settimeout(wait.check(self.wait_diagnostics()))
                    self.console.connect("con")
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    self.check_process()
                    time.sleep(0.05)
                except TimeoutError:
                    wait.fail(self.wait_diagnostics())
            control = socket.socket(socket.AF_UNIX)
            wait = Wait("DHCP QMP socket connects")
            for _ in wait.poll(self.wait_diagnostics):
                control.settimeout(wait.check(self.wait_diagnostics()))
                try:
                    control.connect("qmp")
                    break
                except (FileNotFoundError, ConnectionRefusedError):
                    self.check_process()
                    time.sleep(0.05)
                except TimeoutError:
                    wait.fail(self.wait_diagnostics())
            self.qmp_connection = control
            self.qmp = control.makefile("rwb", buffering=0)
            self.qmp_sequence = 0
            read_line(self.qmp, control, Wait("DHCP QMP greeting"), self.wait_diagnostics)
            self.control("qmp_capabilities")
            self.wait(rb"login:")
            self.console.sendall(b"root\n")
            self.wait(rb"/ # ")
            cmdline = self.property("/kernel/boot", "CommandLine")
            assert [arg for arg in cmdline.split() if arg.startswith("usb_gadget_functions=")] == [
                "usb_gadget_functions=adb"]
        except BaseException:
            self.close()
            raise

    def check_process(self):
        guest_running(self.process)
        status = self.process.poll()
        if status is not None:
            detail = (self.output / "qemu.log").read_text(errors="replace")
            raise RuntimeError(f"QEMU exited with {status}: {detail}")

    def wait(self, pattern, start=0, wait=None, diagnostics=None, clean=False):
        if wait is None:
            wait = Wait(f"DHCP console pattern {pattern!r}")
        if diagnostics is None:
            diagnostics = self.wait_diagnostics
        for _ in wait.poll(diagnostics):
            output = bytes(self.history[start:])
            if clean:
                output = CONSOLE_RECORD.sub(b"", output)
            if re.search(pattern, output):
                return output.decode(errors="replace")
            self.check_process()
            try:
                self.console.settimeout(min(0.2, wait.check(diagnostics())))
                data = self.console.recv(65536)
                if not data:
                    raise RuntimeError("guest console closed")
                self.history.extend(data)
                self.log.write(data)
                self.log.flush()
            except socket.timeout:
                pass

    @staticmethod
    def _echo_bytes(data):
        echoed = bytearray()
        for byte in data:
            if byte in (10, 13):
                echoed.extend(b"\r\n")
            else:
                echoed.append(byte)
        return bytes(echoed)

    def _wait_console(self, predicate, start, wait, diagnostics):
        for _ in wait.poll(diagnostics):
            if predicate(bytes(self.history[start:])):
                return
            self.check_process()
            remaining = wait.check(diagnostics())
            try:
                self.console.settimeout(min(0.2, remaining))
                data = self.console.recv(65536)
                if not data:
                    raise RuntimeError("guest console closed")
                self.history.extend(data)
                self.log.write(data)
                self.log.flush()
            except socket.timeout:
                pass

    def command(self, command, expected_status=0, wait=None, diagnostics=None):
        self.sequence += 1
        marker = f"__NETCTL_RENEW_{self.sequence}__"
        begin = f"{marker}:BEGIN"
        end = f"{marker}:END"
        path = f"/tmp/netctl-renew-{self.sequence}.out"
        start = len(self.history)
        if diagnostics is None:
            diagnostics = self.wait_diagnostics
        send_wait = wait if wait is not None else Wait(f"DHCP sends command {marker}")
        wire = (
            f"{{ {command}; }} >{path} 2>&1; status=$?; "
            f"printf '\\n{begin}\\n'; cat {path}; "
            f"printf '{end} %s\\n' \"$status\"\n").encode()
        body = wire[:-1]
        sent = bytearray()
        for offset in range(0, len(body), SERIAL_CHUNK):
            chunk = body[offset:offset + SERIAL_CHUNK]
            sent.extend(chunk)
            self.console.settimeout(send_wait.check(diagnostics()))
            try:
                self.console.sendall(chunk)
            except TimeoutError:
                send_wait.fail(diagnostics())
            expected = self._echo_bytes(bytes(sent))
            self._wait_console(
                lambda output, expected=expected:
                    expected in CONSOLE_RECORD.sub(b"", output),
                start, send_wait, diagnostics)
        self.console.settimeout(send_wait.check(diagnostics()))
        try:
            self.console.sendall(wire[-1:])
        except TimeoutError:
            send_wait.fail(diagnostics())
        completion = re.search(end + r" \d+\r?\n",
                               output := self.history[start:].decode(errors="replace"))
        if not completion:
            output = self.wait((end + r" \d+\r?\n").encode(), start, wait,
                               diagnostics, clean=True)
        else:
            output = output[:completion.end()]
        status = re.search(end + r" (\d+)\r?\n", output)
        if int(status[1]) != expected_status:
            raise RuntimeError(output)
        frame = re.search(
            r"(?m)^" + re.escape(begin) + r"\r?\n(.*?)\r?\n" +
            re.escape(end) + r" \d+\r?$", output, re.S)
        if not frame:
            raise RuntimeError("no command answer: " + output)
        try:
            return json.loads(frame[1].strip())
        except ValueError as error:
            raise RuntimeError("invalid JSON answer: " + output) from error

    def property(self, path, name):
        return self.command(f"busctl --json get {shlex.quote(path)} {name}")["value"]


    def close(self):
        self.console.close()
        if self.qmp is not None:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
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


def wait_for_dhcp(guest):
    status = None
    unavailable = None

    def readiness():
        return {"status": status, "unavailable": unavailable,
                **guest.wait_diagnostics()}

    wait = Wait("netd becomes ready with DHCP online")
    wait.limit = min(wait.limit, 30)
    wait.deadline = wait.started + wait.limit
    for _ in wait.poll(readiness):
        try:
            status = guest.command("nettools netctl --json status",
                                   wait=wait, diagnostics=readiness)
        except RuntimeError as error:
            if '"name":"NotFound"' not in str(error):
                raise
            unavailable = str(error)
        else:
            unavailable = None
            wait.check(readiness())
            if status.get("online4"):
                return status
        time.sleep(min(0.1, wait.check(readiness())))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--tether", action="store_true", help="exercise DHCP and NAT over isolated links")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    output = Path(args.output).resolve()
    if args.tether:
        from network_tether_test import run_tether

        run_tether(Guest, build, output)
        return
    guest = Guest(build, output)
    try:
        status = wait_for_dhcp(guest)
        connection = status["default4"]
        reply = guest.command("nettools netctl --json link list")
        links = reply.get("Items", reply) if isinstance(reply, dict) else reply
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
