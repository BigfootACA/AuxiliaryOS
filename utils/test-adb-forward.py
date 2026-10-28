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

    def until(self, predicate, what, timeout=15):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            value = predicate()
            if value:
                return value
            self.command("true")
        raise AssertionError(what)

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
    def __init__(self, host, port, authorized=True):
        self.host = host
        self.stream = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.local = 1
        self.device = 0
        self.incoming = []
        self.send(CNXN, 0x01000001, 4096, b"host::features=shell_v2;\0")
        command, _, _, token = self.receive()
        assert command == AUTH and len(token) == 20
        signature = subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", str(self.host.private),
                                    "-pkeyopt", "digest:sha1"], input=token, check=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout
        self.send(AUTH, 2, 0, signature)
        reply = self.receive()
        if authorized:
            assert reply[0] == CNXN
        else:
            assert reply[0] == AUTH and reply[1] == 1, reply

    @staticmethod
    def send_message(stream, command, arg0, arg1, payload=b""):
        stream.sendall(struct.pack("<6I", command, arg0, arg1, len(payload),
                                   sum(payload) & 0xffffffff, command ^ 0xffffffff) + payload)

    def send(self, command, arg0, arg1, payload=b""):
        self.send_message(self.stream, command, arg0, arg1, payload)

    def receive(self):
        data = b""
        while len(data) < 24:
            part = self.stream.recv(24 - len(data))
            if not part:
                raise EOFError("ADB connection closed")
            data += part
        command, arg0, arg1, length, checksum, magic = struct.unpack("<6I", data)
        assert magic == command ^ 0xffffffff and length <= 4096
        payload = b""
        while len(payload) < length:
            part = self.stream.recv(length - len(payload))
            if not part:
                raise EOFError("ADB payload closed")
            payload += part
        assert checksum in (0, sum(payload) & 0xffffffff)
        return command, arg0, arg1, payload

    def ack(self, command, arg0, arg1):
        if command == WRTE:
            self.send(OKAY, arg0, arg1)

    def open(self, destination):
        name = destination.encode() + b"\0"
        self.send(OPEN, self.local, 0, name)
        while True:
            command, arg0, arg1, payload = self.receive()
            if command == OKAY and arg1 == self.local:
                self.device = arg0
                return
            if command == WRTE:
                self.ack(command, arg0, arg1)
                self.incoming.append(payload)
            elif command == CLSE:
                raise ConnectionError(f"ADB refused {destination}")

    def write(self, data):
        for offset in range(0, len(data), 4096):
            chunk = data[offset:offset + 4096]
            self.send(WRTE, self.device, self.local, chunk)
            while True:
                command, arg0, arg1, payload = self.receive()
                if command == OKAY and arg0 == self.device:
                    break
                if command == WRTE:
                    self.ack(command, arg0, arg1)
                    self.incoming.append(payload)
                elif command == CLSE:
                    raise ConnectionError("ADB service closed during write")

    def read(self, length, timeout=5):
        self.stream.settimeout(timeout)
        data = b""
        while len(data) < length:
            if self.incoming:
                part = self.incoming.pop(0)
            else:
                command, arg0, arg1, part = self.receive()
                if command == WRTE:
                    self.ack(command, arg0, arg1)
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
        self.send(CLSE, self.device, self.local)
        try:
            while True:
                command, arg0, arg1, _ = self.receive()
                if command == CLSE:
                    break
                self.ack(command, arg0, arg1)
        except (EOFError, TimeoutError):
            pass
        self.stream.close()


def listening(guest, port):
    suffix = f":{port:04X}"
    for line in guest.command("cat /proc/net/tcp").splitlines():
        fields = line.split()
        if len(fields) > 3 and fields[1].endswith(suffix) and fields[3] == "0A":
            return True
    return False


def wait_port(guest, port, what):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if listening(guest, port):
            return
        time.sleep(0.1)
    raise AssertionError(f"{what} is not listening on port {port}")


def refused(forward, destination):
    forward.send(OPEN, forward.local, 0, destination.encode() + b"\0")
    command, _, _, _ = forward.receive()
    if command == OKAY:
        command, _, _, _ = forward.receive()
    assert command == CLSE, (destination, command)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--preinstalled-key", type=Path)
    parser.add_argument("--auth-only", action="store_true")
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
        cmdline = "loglevel=6 usb_gadget_functions=adb"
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
            key = shlex.quote(host.public.decode())
            guest.command(f"mkdir -p /etc/adb; printf '%s\\n' {key} > /etc/adb/adb_keys; "
                          "chmod 600 /etc/adb/adb_keys")
        configured = [line.split()[0].encode() for line in
                      guest.command("cat /etc/adb/adb_keys").splitlines() if line.split()]
        assert host.public in configured, "selected host key is absent from /etc/adb/adb_keys"
        unlisted = Host(output, "forward-unlisted")
        assert unlisted.public not in configured, "generated rejection key is unexpectedly listed"
        rejected = Forward(unlisted, port, authorized=False)
        rejected.stream.close()
        print("PASS ADB rejects a host key absent from /etc/adb/adb_keys", flush=True)
        accepted = Forward(host, port)
        accepted.stream.close()
        print("PASS ADB authorizes the listed preinstalled host key", flush=True)
        if args.auth_only:
            return

        guest.command("nc -ll -p 23456 -e /bin/cat >/var/adb-forward-echo.log 2>&1 &")
        wait_port(guest, 23456, "echo service")
        forward = Forward(host, port)
        forward.open("tcp:23456")
        payload = bytes(range(256)) * 32
        forward.write(payload)
        assert forward.read(len(payload)) == payload
        forward.close()
        forward = None
        print("PASS ADB forward to a local TCP echo service", flush=True)

        forward = Forward(host, port)
        forward.open("tcp:localhost:23456")
        forward.write(b"explicit address\n")
        assert forward.read(17) == b"explicit address\n"
        forward.close()
        forward = None
        print("PASS ADB forward through localhost", flush=True)

        try:
            guest.command("test -x /bin/sshd")
            have_sshd = True
        except RuntimeError:
            have_sshd = False
        if have_sshd:
            if not listening(guest, 22):
                guest.command("esysctl start sshd >/var/adb-forward-sshd.log 2>&1")
            wait_port(guest, 22, "sshd")
            forward = Forward(host, port)
            forward.open("tcp:22")
            banner = forward.read(7)
            while b"\n" not in banner and len(banner) < 256:
                banner += forward.read(1)
            assert banner.startswith(b"SSH-2.0-"), banner
            forward.close()
            forward = None
            print("PASS ADB forward to sshd", flush=True)
        else:
            print("SKIP ADB forward to sshd: /bin/sshd is absent", flush=True)

        for destination in ("tcp:not-a-port", "tcp:1", "tcp:192.0.2.1:23456",
                            "reverse:forward:tcp:23457;tcp:23456"):
            forward = Forward(host, port)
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
