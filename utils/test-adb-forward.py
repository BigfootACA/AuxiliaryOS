#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise ADB forwarding to guest TCP services over the real adbd."""
import argparse
import base64
import importlib.util
import json
import os
from pathlib import Path
import shlex
import socket
import struct
import subprocess
import tempfile
import time
from test_wait import Wait, recv_exact

spec = importlib.util.spec_from_file_location(
    "desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(desktop)
CNXN, AUTH, OPEN, OKAY, WRTE, CLSE = (int.from_bytes(value, "little") for value in
                                     (b"CNXN", b"AUTH", b"OPEN", b"OKAY", b"WRTE", b"CLSE"))


class Guest(desktop.Desktop):
    def get(self, path, name):
        output = self.command(f"busctl --json get {path} {name}")
        for line in output.splitlines():
            if line.startswith("{"):
                value = json.loads(line)
                if "value" in value:
                    return value["value"]
        raise RuntimeError(output)

    def until(self, predicate, what):
        value = None
        for _ in Wait(what).poll(lambda: {"value": value, **self.wait_diagnostics()}):
            value = predicate()
            if value:
                return value
            self.command("true")

    def tcp(self, method, value=None):
        generation = self.call("/kernel/adb", method, value)["generation"]
        state = self.until(
            lambda: (s if (s := self.get(
                "/kernel/adb", "Tcp"))["generation"] == generation else None),
            "TCP configuration did not finish")
        assert state["error"] == 0, state
        assert state["listening"] == (method == "TcpStart"), state
        return state


class Host:
    def __init__(self, output, name, private=None):
        self.private = private or output / f"{name}.pem"
        if not private:
            subprocess.run(["openssl", "genpkey", "-algorithm", "RSA",
                            "-pkeyopt", "rsa_keygen_bits:2048", "-out", str(self.private)],
                           check=True, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            self.private.chmod(0o600)
        modulus = subprocess.check_output(["openssl", "rsa", "-in", str(self.private),
                                           "-noout", "-modulus"], stderr=subprocess.DEVNULL)
        n = int(modulus.decode().strip().split("=")[1], 16)
        raw = (struct.pack("<II", 64, -pow(n, -1, 1 << 32) & 0xffffffff) +
               n.to_bytes(256, "little") + pow(2, 4096, n).to_bytes(256, "little") +
               struct.pack("<I", 65537))
        self.public = base64.b64encode(raw)


class Forward:
    def __init__(self, host, port, guest, authorized=True, authenticate=True,
                 timeout=None):
        self.host = host
        self.guest = guest
        self.destination = f"ADB authentication on port {port}"
        self.last_command = None
        self.last_length = None
        self.closed = False
        self.local = 1
        self.device = 0
        self.incoming = []
        wait = Wait(self.destination, timeout)
        try:
            self.stream = socket.create_connection(("127.0.0.1", port), timeout=wait.check(self.state()))
        except TimeoutError:
            wait.fail(self.state())
        self.send(CNXN, 0x01000001, 4096, b"host::features=shell_v2;\0", wait=wait)
        command, _, _, token = self.receive(wait)
        if not authenticate:
            assert command == CNXN, command
            return
        assert command == AUTH and len(token) == 20
        try:
            signature = subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", str(self.host.private),
                                        "-pkeyopt", "digest:sha1"], input=token, check=True,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       timeout=wait.check(self.state())).stdout
        except subprocess.TimeoutExpired:
            wait.fail({**self.state(), "phase": "authentication signature"})
        self.send(AUTH, 2, 0, signature, wait=wait)
        reply = self.receive(wait)
        if authorized:
            assert reply[0] == CNXN
        else:
            assert reply[0] == AUTH and reply[1] == 1, reply

    @staticmethod
    def send_message(stream, command, arg0, arg1, payload=b""):
        stream.sendall(struct.pack("<6I", command, arg0, arg1, len(payload),
                                   sum(payload) & 0xffffffff, command ^ 0xffffffff) + payload)

    def state(self):
        return {"destination": self.destination, "local": self.local,
                "device": self.device, "last_command": self.last_command,
                "frame_length": self.last_length, **self.guest.wait_diagnostics()}

    def send(self, command, arg0, arg1, payload=b"", *, wait=None):
        wait = wait or Wait(f"ADB sends frame to {self.destination}")
        self.stream.settimeout(wait.check(self.state()))
        try:
            self.send_message(self.stream, command, arg0, arg1, payload)
        except TimeoutError:
            wait.fail(self.state())

    def receive(self, wait=None):
        wait = wait or Wait(f"ADB frame from {self.destination}")
        data = recv_exact(self.stream, 24, wait, self.state)
        command, arg0, arg1, length, checksum, magic = struct.unpack("<6I", data)
        self.last_command = command.to_bytes(4, "little").decode(errors="replace")
        self.last_length = length
        assert magic == command ^ 0xffffffff and length <= 4096
        payload = recv_exact(self.stream, length, wait, self.state)
        assert checksum in (0, sum(payload) & 0xffffffff)
        if command == CLSE and arg1 == self.local:
            self.closed = True
        return command, arg0, arg1, payload

    def ack(self, command, arg0, arg1, wait=None):
        if command == WRTE:
            self.send(OKAY, arg1, arg0, wait=wait)

    def open(self, destination):
        self.destination = destination
        self.closed = False
        wait = Wait(f"ADB opens {destination}")
        name = destination.encode() + b"\0"
        self.send(OPEN, self.local, 0, name, wait=wait)
        for _ in wait.poll(self.state):
            command, arg0, arg1, payload = self.receive(wait)
            if command == OKAY and arg1 == self.local:
                self.device = arg0
                return
            if command == WRTE:
                self.ack(command, arg0, arg1, wait)
                self.incoming.append(payload)
            elif command == CLSE:
                raise ConnectionError(f"ADB refused {destination}")

    def write(self, data):
        for offset in range(0, len(data), 4096):
            chunk = data[offset:offset + 4096]
            wait = Wait(f"ADB write acknowledgement at offset {offset}")
            self.send(WRTE, self.local, self.device, chunk, wait=wait)
            for _ in wait.poll(self.state):
                command, arg0, arg1, payload = self.receive(wait)
                if command == OKAY and arg0 == self.device and arg1 == self.local:
                    break
                if command == WRTE:
                    self.ack(command, arg0, arg1, wait)
                    self.incoming.append(payload)
                elif command == CLSE:
                    raise ConnectionError("ADB service closed during write")

    def read(self, length, wait=None):
        data = b""
        wait = wait or Wait(f"ADB reads {length} bytes from {self.destination}")
        while len(data) < length:
            wait.check({**self.state(), "read_bytes": len(data), "wanted_bytes": length})
            if self.incoming:
                part = self.incoming.pop(0)
            else:
                command, arg0, arg1, part = self.receive(wait)
                if command == WRTE:
                    self.ack(command, arg0, arg1, wait)
                elif command == CLSE:
                    raise EOFError("ADB service closed")
                else:
                    continue
            take = part[:length - len(data)]
            data += take
            if len(take) != len(part):
                self.incoming.insert(0, part[len(take):])
        assert len(data) == length, (len(data), length)
        return data

    def close(self):
        if not self.device or self.closed:
            self.stream.close()
            return
        wait = Wait(f"ADB closes {self.destination}")
        self.send(CLSE, self.local, self.device, wait=wait)
        try:
            for _ in wait.poll(self.state):
                command, arg0, arg1, _ = self.receive(wait)
                if command == CLSE and arg1 == self.local:
                    break
                self.ack(command, arg0, arg1, wait)
        except EOFError:
            pass
        finally:
            self.stream.close()

    def service(self, destination, keep=False):
        self.open(destination)
        result = bytearray()
        wait = Wait(f"ADB service {destination}")
        for _ in wait.poll(self.state):
            command, arg0, arg1, payload = self.receive(wait)
            if command == WRTE:
                self.ack(command, arg0, arg1, wait)
                result.extend(payload)
            elif command == CLSE:
                break
        self.device = 0
        self.local += 1
        if not keep:
            self.stream.close()
        return bytes(result)


def listening(guest, port):
    suffix = f":{port:04X}"
    for line in guest.command("cat /proc/net/tcp").splitlines():
        fields = line.split()
        if len(fields) > 3 and fields[1].endswith(suffix) and fields[3] == "0A":
            return True
    return False


def wait_port(guest, port, what):
    for _ in Wait(f"{what} listens on port {port}").poll(guest.wait_diagnostics):
        if listening(guest, port):
            return
        time.sleep(0.1)


def refused(forward, destination):
    forward.send(OPEN, forward.local, 0, destination.encode() + b"\0")
    command, _, _, _ = forward.receive()
    if command == OKAY:
        command, _, _, _ = forward.receive()
    assert command == CLSE, (destination, command)


def open_on(forward, destination):
    local = forward.local
    forward.local += 1
    forward.send(OPEN, local, 0, destination.encode() + b"\0")
    return local


def await_okay(forward, local, wait):
    for _ in wait.poll(forward.state):
        command, arg0, arg1, payload = forward.receive(wait)
        if command == OKAY and arg1 == local:
            forward.device = arg0
            return arg0
        if command == WRTE:
            forward.ack(command, arg0, arg1, wait)
        elif command == CLSE:
            raise ConnectionError(f"ADB refused local id {local}")


def await_ack(control, device, host, wait):
    for _ in wait.poll(control.state):
        command, arg0, arg1, payload = control.receive(wait)
        if command == OKAY and (arg0, arg1) == (device, host):
            return
        if command == WRTE:
            control.ack(command, arg0, arg1, wait)
        elif command == CLSE:
            raise EOFError("ADB reverse stream closed")


def check_backlog_stop(host, port, guest):
    guest.command("adb-peer-test hold adb-backlog >/tmp/adb-backlog.log 2>&1 &")
    guest.until(lambda: "ready" in guest.command("cat /tmp/adb-backlog.log"),
                "backlog fixture to listen")
    control = Forward(host, port, guest)
    destination = "localabstract:adb-backlog"
    wait = Wait("fill the local listener backlog", 10)
    await_okay(control, open_on(control, destination), wait)
    time.sleep(0.1)
    await_okay(control, open_on(control, destination), wait)
    time.sleep(0.2)
    control.stream.close()
    recovered = Forward(host, port, guest, timeout=10)
    recovered.stream.close()
    print("PASS ADB cancels a local connect blocked on a full backlog", flush=True)


def check_reverse_no_read(host, port, guest):
    control = Forward(host, port, guest)
    device_port = 23471
    response = control.service(
        f"reverse:forward:tcp:{device_port};tcp:127.0.0.1:1", keep=True)
    assert response == b"OKAY", response
    guest.command(
        f"adb-peer-test hold-tcp {device_port} >/tmp/adb-reverse-no-read.log 2>&1 &")
    guest.until(lambda: "ready" in guest.command(
        "cat /tmp/adb-reverse-no-read.log"), "device client to connect without reading")
    wait = Wait("reverse stream reaches the host", 10)
    command, device_id, _, _ = control.receive(wait)
    assert command == OPEN, command
    host_id = 600
    control.send(OKAY, host_id, device_id)
    stalled = False
    try:
        for _ in range(128):
            control.send(WRTE, host_id, device_id, b"x" * 4096,
                         wait=Wait("reverse data to the device", 5))
            await_ack(control, device_id, host_id,
                      Wait("device to acknowledge forwarded data", 2))
    except TimeoutError:
        stalled = True
    assert stalled, "a device peer that does not read did not stop the forwarder"
    control.stream.close()
    recovered = Forward(host, port, guest, timeout=10)
    assert protocol_string(recovered.service("reverse:list-forward", keep=True)) == b""
    recovered.stream.close()
    print("PASS ADB tears down a reverse stream whose peer stops reading", flush=True)


def reverse_client(guest, port, log):
    output = guest.command(
        f"sh -c 'adb-peer-test hold-tcp {port} >{log} 2>&1 & echo $!'")
    for line in reversed(output.splitlines()):
        if line.strip().isdigit():
            return int(line), Wait(f"reverse client on port {port}", 10)
    raise AssertionError(f"cannot find reverse client PID in {output!r}")


def check_reverse_interrupt(host, port, guest):
    control = Forward(host, port, guest)
    device_port = 23472
    response = control.service(
        f"reverse:forward:tcp:{device_port};tcp:127.0.0.1:1", keep=True)
    assert response == b"OKAY", response
    pid, wait = reverse_client(guest, device_port, "/tmp/adb-reverse-cut.log")
    guest.until(lambda: "ready" in guest.command("cat /tmp/adb-reverse-cut.log"),
                "reverse client to connect")
    command, device_id, _, _ = control.receive(wait)
    assert command == OPEN, command
    host_id = 601
    control.send(OKAY, host_id, device_id)
    control.send(WRTE, host_id, device_id, b"cut")
    await_ack(control, device_id, host_id, Wait("reverse client to acknowledge", 5))
    guest.command(f"kill -9 {pid}")
    closed = False
    wait = Wait("device-side reverse stream to close", 10)
    for _ in wait.poll(control.state):
        command, arg0, arg1, _ = control.receive(wait)
        if (command, arg0, arg1) == (CLSE, device_id, host_id):
            closed = True
            break
        control.ack(command, arg0, arg1, wait)
    assert closed, "an interrupted reverse stream was not closed"
    control.service(f"reverse:killforward:tcp:{device_port}", keep=True)
    control.stream.close()
    print("PASS ADB closes a reverse stream when the device transfer is interrupted",
          flush=True)


def check_reverse_limits(control):
    response = control.service(
        "reverse:forward:tcp:1023;tcp:127.0.0.1:1", keep=True)
    assert response[:4] == b"FAIL" and b"Permission denied" in response[8:], response
    name = "socket-" + "n" * 100
    response = control.service(
        f"reverse:forward:localabstract:{name};tcp:127.0.0.1:1", keep=True)
    assert response == b"OKAY", response
    assert control.service(
        f"reverse:killforward:localabstract:{name}", keep=True) == b"OKAY"
    response = control.service(
        f"reverse:forward:localabstract:{name}x;tcp:127.0.0.1:1", keep=True)
    assert response[:4] == b"FAIL", response
    print("PASS ADB rejects privileged reverse ports and overlong socket names",
          flush=True)


def protocol_string(payload):
    assert len(payload) >= 4 and int(payload[:4], 16) == len(payload) - 4, payload
    return payload[4:]


def unix_echo(guest):
    unit_dir = "/etc/esysmgr/units"
    units = {
        "adb-echo": """name: adb-echo
type: service
service:
  mode: once
  actions:
    start:
      command: /bin/sh -c 'exec /bin/cat <&3 >&3'
""",
        "adb-echo-socket": """name: adb-echo-socket
type: socket
socket:
  service: adb-echo
  listen: [unix:///run/adb-echo.sock, unix://@adb-echo]
  accept: true
""",
    }
    guest.command(f"mkdir -p {unit_dir}")
    for name, contents in units.items():
        escaped = shlex.quote(contents.replace("\n", "\\n"))
        guest.command(f"printf '%b' {escaped} >{unit_dir}/{name}.yaml")
    guest.command("esysctl daemon-reload")
    guest.command("esysctl start adb-echo-socket")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--preinstalled-key", type=Path)
    parser.add_argument("--auth-only", action="store_true")
    parser.add_argument("--skip-sshd", action="store_true",
                        help="skip the optional SSH banner check")
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="adb-forward-", dir=build))
    print("logs:", output, flush=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=adb,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=adb")
    guest = Guest.__new__(Guest)
    forward = None
    try:
        cmdline = "loglevel=4 usb_gadget_functions=adb"
        gadget_args = [arg for arg in cmdline.split()
                       if arg.startswith("usb_gadget_functions=")]
        assert gadget_args == ["usb_gadget_functions=adb"], gadget_args
        guest.__init__(build, output, qemu_args=extra, cmdline=cmdline,
                       initrd="test-initramfs.cpio")
        running_args = guest.command("cat /proc/cmdline").split()
        gadget_args = [arg for arg in running_args
                       if arg.startswith("usb_gadget_functions=")]
        assert gadget_args == ["usb_gadget_functions=adb"], running_args
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        if args.preinstalled_key:
            private = args.preinstalled_key.expanduser()
            host = Host(output, "forward-host", private)
        else:
            host = Host(output, "forward-host")
            guest.command("mkdir -p /etc/adb; : >/etc/adb/adb_keys")
            key = host.public.decode()
            for offset in range(0, len(key), 64):
                chunk = shlex.quote(key[offset:offset + 64])
                guest.command(f"printf '%s' {chunk} >>/etc/adb/adb_keys")
            guest.command("printf '\\n' >>/etc/adb/adb_keys; chmod 600 /etc/adb/adb_keys")
        configured = [line.split()[0].encode() for line in
                      guest.command("cat /etc/adb/adb_keys").splitlines() if line.split()]
        assert host.public in configured, "selected host key is absent from /etc/adb/adb_keys"
        unlisted = Host(output, "forward-unlisted")
        assert unlisted.public not in configured, "generated rejection key is unexpectedly listed"
        rejected = Forward(unlisted, port, guest, authorized=False)
        for destination in (b"localabstract:adb-echo\0",
                            b"reverse:forward:tcp:23457;tcp:23456\0"):
            rejected.send(OPEN, 1, 0, destination)
            rejected.stream.settimeout(0.5)
            try:
                assert not rejected.stream.recv(1), destination
            except TimeoutError:
                pass
        rejected.stream.close()
        print("PASS ADB denies local and reverse services to an unlisted key", flush=True)
        accepted = Forward(host, port, guest)
        accepted.stream.close()
        print("PASS ADB authorizes the listed preinstalled host key", flush=True)
        if args.auth_only:
            return

        unix_echo(guest)
        for destination in ("localabstract:adb-echo",
                            "localfilesystem:/run/adb-echo.sock"):
            forward = Forward(host, port, guest)
            forward.open(destination)
            forward.write(b"local socket echo\n")
            assert forward.read(18) == b"local socket echo\n"
            forward.close()
            forward = None
            print("PASS ADB connects to " + destination, flush=True)

        guest.command(
            "adb-peer-test echo-tcp 23456 >/var/adb-forward-echo.log 2>&1 &")
        wait_port(guest, 23456, "echo service")
        forward = Forward(host, port, guest)
        forward.open("tcp:23456")
        payload = bytes(range(256)) * 32
        forward.write(payload)
        assert forward.read(len(payload)) == payload
        forward.close()
        forward = None
        print("PASS ADB forward to a local TCP echo service", flush=True)

        guest.command(
            "adb-peer-test echo-tcp 23460 >/var/adb-forward-localhost.log 2>&1 &")
        wait_port(guest, 23460, "localhost echo service")
        forward = Forward(host, port, guest)
        forward.open("tcp:localhost:23460")
        forward.write(b"explicit address\n")
        assert forward.read(17) == b"explicit address\n"
        forward.close()
        forward = None
        print("PASS ADB forward through localhost", flush=True)

        try:
            have_sshd = not args.skip_sshd
            if have_sshd:
                guest.command("test -x /bin/sshd")
        except RuntimeError:
            have_sshd = False
        if have_sshd:
            if not listening(guest, 22):
                guest.command("esysctl start sshd >/var/adb-forward-sshd.log 2>&1")
            wait_port(guest, 22, "sshd")
            forward = Forward(host, port, guest)
            forward.open("tcp:22")
            banner_wait = Wait("forwarded SSH banner ends in newline")
            banner = forward.read(7, banner_wait)
            while b"\n" not in banner and len(banner) < 256:
                banner += forward.read(1, banner_wait)
            assert banner.startswith(b"SSH-2.0-"), banner
            forward.close()
            forward = None
            print("PASS ADB forward to sshd", flush=True)
        else:
            reason = ("disabled by --skip-sshd" if args.skip_sshd
                      else "/bin/sshd is absent")
            print("SKIP ADB forward to sshd: " + reason, flush=True)

        reverse_host = "tcp:127.0.0.1:23456"
        control = Forward(host, port, guest)
        response = control.service("reverse:forward:tcp:23457;" + reverse_host,
                                   keep=True)
        assert response == b"OKAY", response
        print("PASS ADB reverse creates a loopback listener", flush=True)

        response = control.service("reverse:list-forward", keep=True)
        assert protocol_string(response) == (
            b"(reverse) tcp:23457 " + reverse_host.encode() + b"\n"), response
        print("PASS ADB reverse lists transport rules", flush=True)

        response = control.service(
            "reverse:forward:norebind:tcp:23457;" + reverse_host, keep=True)
        assert response[:4] == b"FAIL" and protocol_string(response[4:]), response
        print("PASS ADB reverse norebind rejects conflicts", flush=True)
        response = control.service(
            "reverse:forward:tcp:10.0.2.15:23459;" + reverse_host, keep=True)
        assert response[:4] == b"FAIL" and protocol_string(response[4:]), response
        print("PASS ADB reverse rejects a non-loopback bind", flush=True)

        with socket.socket() as reverse_server:
            reverse_server.bind(("127.0.0.1", 0))
            reverse_port = reverse_server.getsockname()[1]
            reverse_server.listen(1)
            reverse_server.settimeout(10)
            response = control.service(
                f"reverse:forward:tcp:23458;tcp:127.0.0.1:{reverse_port}",
                keep=True)
            assert response == b"OKAY", response
            guest.command(
                "(printf 'reverse-data\\n'; sleep 10) | nc -w 10 127.0.0.1 23458 "
                ">/var/adb-reverse-echo.log 2>&1 &")
            command, device_id, _, destination = control.receive()
            assert command == OPEN
            assert destination == f"tcp:127.0.0.1:{reverse_port}".encode() + b"\0"
            host_id = 100
            control.send(OKAY, host_id, device_id)
            command, arg0, arg1, payload = control.receive()
            assert command == WRTE and arg0 == device_id and arg1 == host_id
            control.ack(command, arg0, arg1)
            with socket.create_connection(("127.0.0.1", reverse_port), timeout=10) as client:
                client.sendall(payload)
                service, _ = reverse_server.accept()
                with service:
                    service.sendall(service.recv(4096))
                    echoed = client.recv(len(payload))
            assert echoed == payload
            control.send(WRTE, host_id, device_id, echoed)
            command, arg0, arg1, _ = control.receive()
            assert (command, arg0, arg1) == (OKAY, device_id, host_id), (
                control.state(), command, arg0, arg1)
            guest.until(lambda: "reverse-data" in guest.command(
                "cat /var/adb-reverse-echo.log"), "device receives the reverse echo")
            control.send(CLSE, host_id, device_id)
            assert control.receive()[:3] == (CLSE, device_id, host_id)
        print("PASS ADB reverse bridges a device connection to the host", flush=True)

        # Keep eight OPENs pending while a ninth device client connects.
        pending = []
        for _ in range(8):
            guest.command("(sleep 60 | nc -w 60 127.0.0.1 23457) >/dev/null 2>&1 &")
            command, device_id, _, _ = control.receive()
            assert command == OPEN, command
            pending.append(device_id)
        guest.command("printf overflow | nc -w 5 127.0.0.1 23457 >/dev/null 2>&1 || true")
        control.stream.settimeout(0.5)
        try:
            unexpected = control.stream.recv(1)
        except TimeoutError:
            unexpected = None
        assert unexpected is None, "a ninth reverse stream reached the host"
        for device_id in pending:
            control.send(CLSE, host_id, device_id)
            assert control.receive()[:3] == (CLSE, device_id, host_id)
        print("PASS ADB reverse enforces the simultaneous connection limit", flush=True)

        response = control.service("reverse:killforward:tcp:23457", keep=True)
        assert response == b"OKAY", response
        for index in range(15):
            response = control.service(
                f"reverse:forward:localabstract:adb-rule-{index};{reverse_host}",
                keep=True)
            assert response == b"OKAY", response
        response = control.service(
            "reverse:forward:localabstract:adb-over-limit;" + reverse_host, keep=True)
        assert response[:4] == b"FAIL" and protocol_string(response[4:]), response
        print("PASS ADB reverse enforces the transport rule limit", flush=True)
        response = control.service("reverse:killforward-all", keep=True)
        assert response == b"OKAY", response
        assert protocol_string(control.service("reverse:list-forward", keep=True)) == b""
        print("PASS ADB reverse removes rules", flush=True)

        assert control.service("reverse:forward:tcp:23457;" + reverse_host) == b"OKAY"
        control = Forward(host, port, guest)
        assert protocol_string(control.service("reverse:list-forward", keep=True)) == b""
        assert control.service("reverse:forward:tcp:23457;" + reverse_host) == b"OKAY"
        print("PASS ADB reverse releases listeners on disconnect", flush=True)

        control = Forward(host, port, guest)
        check_reverse_limits(control)
        control.stream.close()
        check_backlog_stop(host, port, guest)
        check_reverse_no_read(host, port, guest)
        check_reverse_interrupt(host, port, guest)

        forward = Forward(host, port, guest)
        response = forward.service("localreserved:adbd-test")
        assert response.startswith(b"FAIL: localreserved"), response
        print("PASS ADB rejects localreserved with a clear failure", flush=True)

        for destination in ("tcp:not-a-port", "tcp:1", "tcp:192.0.2.1:23456"):
            forward = Forward(host, port, guest)
            refused(forward, destination)
            forward.stream.close()
            forward = None
        print("PASS invalid forward and unsupported reverse requests close cleanly", flush=True)
        print("ADB forwarding: all checks passed", flush=True)
    finally:
        if forward:
            forward.stream.close()
        guest.close()


if __name__ == "__main__":
    main()
