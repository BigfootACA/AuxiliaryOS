#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Portal regression tests using the real WM, seat and ADB TCP transport."""
import argparse
import base64
import hashlib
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
from PIL import Image, ImageStat

spec = importlib.util.spec_from_file_location("desktop", Path(__file__).with_name("test-confd-desktop.py"))
desktop = importlib.util.module_from_spec(spec)
spec.loader.exec_module(desktop)
CNXN, AUTH, OPEN, OKAY, WRTE, CLSE = (int.from_bytes(v, "little") for v in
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

    def tcp(self, method, value=None):
        generation = self.call("/kernel/adb", method, value)["generation"]
        state = self.until(lambda: (s if (s := self.get("/kernel/adb", "Tcp"))["generation"] == generation else None),
                           "TCP configuration did not finish")
        assert state["error"] == 0, state
        assert state["listening"] == (method == "TcpStart"), state
        return state

    def scene(self):
        return self.get("/desktop/wm/0", "Scene")

    def until(self, predicate, what):
        value = None
        for _ in Wait(what).poll(lambda: {"value": value, **self.wait_diagnostics()}):
            value = predicate()
            if value:
                return value
            self.command("true")

    def modal(self):
        return next((request for request in self.call("/system/portal", "List") if request["active"]), None)

    def capture_modal(self, output, name):
        modal = self.modal()
        if not modal:
            return False
        path = output / f"{name}.ppm"
        self.control("screendump", {"filename": str(path)})
        with Image.open(path) as pixels:
            extrema = ImageStat.Stat(pixels.crop((250, 300, 770, 460))).extrema
            if max(high - low for low, high in extrema) < 64:
                return False
            pixels.save(output / f"{name}.png")
        return True

    def press(self, code, down=None):
        for pressed in ((True, False) if down is None else (down,)):
            self.control("input-send-event", {"events": [
                {"type": "key", "data": {"down": pressed, "key": {"type": "qcode", "data": code}}}]})
            self.command("true")

    def click(self, x, y):
        self.control("input-send-event", {"events": [
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // 1023}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // 767}},
            {"type": "btn", "data": {"down": True, "button": "left"}}]})
        time.sleep(0.1)
        self.control("input-send-event", {"events": [
            {"type": "btn", "data": {"down": False, "button": "left"}}]})
        time.sleep(0.5)

    def approval(self, remember=False):
        if remember:
            self.press("shift", True)
            self.press("tab")
            self.press("shift", False)
            self.press("ret")
            self.press("tab")
        self.press("tab")
        self.press("ret")

    def question(self, name):
        value = {"kind": "permission", "title": name, "requester": "portal regression",
                 "body": "Real window manager and keyboard seat", "choices": ["Deny", "Allow"],
                 "timeout": 120000}
        self.command("busctl --json --timeout 300000 call /system/portal Request " +
                     shlex.quote(json.dumps(value)) + " >/var/portal-answer 2>&1 &")
        try:
            return self.until(self.modal, "portal did not show")
        except AssertionError:
            print(self.command("cat /var/portal-answer"), flush=True)
            print(self.command("busctl --json call /system/portal List"), flush=True)
            raise


class Host:
    def __init__(self, output, name):
        self.private = output / f"{name}.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
                        "-out", str(self.private)], check=True, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        self.private.chmod(0o600)
        modulus = subprocess.check_output(["openssl", "rsa", "-in", str(self.private),
                                           "-noout", "-modulus"], stderr=subprocess.DEVNULL)
        n = int(modulus.decode().strip().split("=")[1], 16)
        raw = (struct.pack("<II", 64, -pow(n, -1, 1 << 32) & 0xffffffff) + n.to_bytes(256, "little") +
               pow(2, 4096, n).to_bytes(256, "little") + struct.pack("<I", 65537))
        self.public = base64.b64encode(raw)
        digest = hashlib.md5(raw).hexdigest().upper()
        self.fingerprint = ":".join(digest[i:i + 2] for i in range(0, len(digest), 2))

    @staticmethod
    def send(stream, command, arg0, arg1, payload=b""):
        stream.sendall(struct.pack("<6I", command, arg0, arg1, len(payload), sum(payload) & 0xffffffff,
                                   command ^ 0xffffffff) + payload)

    @staticmethod
    def receive(stream):
        wait = Wait("portal ADB frame completes")
        state = {"destination": stream.getpeername(), "command": None, "frame_length": None}
        def exact(length):
            return recv_exact(stream, length, wait, lambda: state)
        command, a, b, length, checksum, magic = struct.unpack("<6I", exact(24))
        state.update(command=command, frame_length=length)
        assert magic == command ^ 0xffffffff and length <= 4096
        payload = exact(length)
        assert checksum in (0, sum(payload) & 0xffffffff)
        return command, a, b, payload

    def connect(self, port):
        wait = Wait(f"portal ADB connection to port {port}")
        try:
            stream = socket.create_connection(("127.0.0.1", port), timeout=wait.check({"connected": False}))
        except TimeoutError:
            wait.fail({"destination": ("127.0.0.1", port), "connected": False})
        self.send(stream, CNXN, 0x01000001, 4096, b"host::features=shell_v2;\0")
        command, a, _, token = self.receive(stream)
        assert command == AUTH and a == 1 and len(token) == 20
        signature = subprocess.run(["openssl", "pkeyutl", "-sign", "-inkey", str(self.private),
                                    "-pkeyopt", "digest:sha1"], input=token, check=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout
        self.send(stream, AUTH, 2, 0, signature)
        reply = self.receive(stream)
        if reply[0] == CNXN:
            return stream, True
        assert reply[0:2] == (AUTH, 1) and len(reply[3]) == 20 and reply[3] != token
        self.send(stream, AUTH, 3, 0, self.public + b" portal-test\0")
        return stream, False

    def unauthorized(self, stream):
        stream.settimeout(0.2)
        try:
            response = stream.recv(1)
            assert not response, "unknown host received authorization data"
        except socket.timeout:
            pass
        finally:
            stream.settimeout(Wait("portal ADB stream operation").limit)

    def shell(self, stream):
        self.send(stream, OPEN, 1, 0,
                  b"shell,v2,raw:grep -E '^(Uid|Gid):' /proc/self/status\0")
        output = b""
        for _ in range(20):
            command, local, remote, payload = self.receive(stream)
            assert remote == 1
            if command == WRTE:
                output += payload
                self.send(stream, OKAY, 1, local)
            elif command == CLSE:
                break
            else:
                assert command == OKAY
        assert b"Uid:\t2000\t2000\t2000\t2000" in output and \
            b"Gid:\t2000\t2000\t2000\t2000" in output, output


def geometry(guest, output):
    guest.command("calculator >/var/portal-calculator 2>&1 &")
    calculator = guest.until(lambda: next((w["ref"] for w in guest.scene()["tasks"]
                                           if w["title"] == "Calculator" and w["visible"]), None),
                             "calculator missing")
    for mode in ("desktop", "mobile"):
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        modal = guest.question(mode)
        assert not any(w["title"] == "System request" for w in guest.scene()["tasks"])
        guest.until(lambda: guest.scene()["active"] != calculator,
                    "modal did not receive keyboard focus")
        active_desktop = guest.scene()["desktop"]
        guest.call("/system/config", "Set", {
            "path": "/desktop/shell/mode", "value": "mobile" if mode == "desktop" else "desktop"
        })
        guest.until(lambda: guest.capture_modal(output, f"{mode}-transition"), "modal disappeared during shell layout change")
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        guest.press("ctrl", True)
        guest.press("alt", True)
        guest.press("right")
        guest.press("alt", False)
        guest.press("ctrl", False)
        guest.click(75, 15)
        assert guest.modal()["id"] == modal["id"]
        assert guest.scene()["desktop"] == active_desktop
        guest.until(lambda: guest.capture_modal(output, mode), "modal was not drawn on the output")
        guest.press("esc")
        guest.until(lambda: not guest.modal(), "Escape did not answer modal")
        guest.until(lambda: '"reason":"choice"' in guest.command("cat /var/portal-answer"),
                    "Escape did not return a user choice")
        guest.until(lambda: guest.scene()["active"] == calculator,
                    "closing modal did not restore focus")
    print("PASS real WM: fullscreen, task list, focus, desktop shortcut, keyboard and panels", flush=True)


def network(guest, output, port):
    guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
    status = guest.command("busctl --json get /kernel/adb Tcp")
    assert '"listening":false' in status and '"enabled":false' in status, status
    guest.command("mkdir -m 700 /var/portal-trust")
    guest.call("/system/secrets", "Initialize", {"path": "/var/portal-trust/data", "key": "/var/portal-trust/key"})
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    host = Host(output, "host")
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "unknown TCP host did not ask")
    pending = guest.call("/system/portal", "TestInspect")
    expected_fingerprint = "Computer RSA key fingerprint:\n" + host.fingerprint
    assert pending and pending[0]["request"]["body"] == expected_fingerprint, pending
    print("PASS portal displays the peer key fingerprint exactly", flush=True)
    host.unauthorized(stream)
    guest.press("esc")
    guest.until(lambda: not guest.modal(), "denied TCP dialog stayed open")
    host.unauthorized(stream)
    stream.close()
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "denied host became trusted")
    guest.approval()
    assert host.receive(stream)[0] == CNXN
    guest.until(lambda: not guest.modal(), "allow-once dialog did not finish")
    host.shell(stream)
    stream.close()
    guest.tcp("TcpStop")
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "allow once persisted trust")
    guest.approval(remember=True)
    assert host.receive(stream)[0] == CNXN
    guest.until(lambda: not guest.modal(), "remember dialog did not finish")
    host.shell(stream)
    stream.close()
    guest.command("rm /etc/adb/adb_keys")
    guest.call("/system/secrets", "Lock")
    guest.call("/system/secrets", "Open", {"path": "/var/portal-trust/data", "key": "/var/portal-trust/key"})
    stream, trusted = host.connect(port)
    if not trusted:
        assert host.receive(stream)[0] == CNXN
    assert not guest.modal()
    host.shell(stream)
    stream.close()
    other = Host(output, "other-host")
    stream, trusted = other.connect(port)
    assert not trusted
    guest.until(guest.modal, "different key inherited trust")
    guest.tcp("TcpStop")
    guest.until(lambda: not guest.call("/system/portal", "List"), "TCP stop left pending authorization")
    try:
        assert stream.recv(1) == b""
    except ConnectionResetError:
        pass
    stream.close()
    print("PASS TCP ADB: default off, unknown, deny, allow once, shell, remember, reopen, different key, stop", flush=True)


def startup(build, output, extra, port):
    guest = Guest.__new__(Guest)
    try:
        guest.__init__(build, output, qemu_args=extra,
                       cmdline="loglevel=6 adb_tcp_port=5555 adb_tcp_interface=eth0")
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.until(lambda: '"listening":true' in guest.command("busctl --json get /kernel/adb Tcp"),
                    "cmdline did not enable TCP")
        guest.tcp("TcpStop")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        guest.command("esysctl stop desktop-session")
        host = Host(output, "headless-host")
        stream, trusted = host.connect(port)
        assert not trusted
        host.unauthorized(stream)
        host.send(stream, OPEN, 1, 0, b"shell:id\0")
        host.unauthorized(stream)
        guest.tcp("TcpStop")
        stream.close()
        print("PASS TCP cmdline and no-GUI authorization remains denied", flush=True)
    finally:
        guest.close()


def locked(guest, output, port):
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    host = Host(output, "locked-host")
    stream, trusted = host.connect(port)
    assert not trusted

    pending = guest.until(guest.modal, "ADB request was not queued before lock")
    pending_id = pending["id"]
    guest.call("/system/config", "Set", {"path": "/desktop/shell/idle_lock_sec", "value": 2})
    guest.call("/system/config", "Set", {"path": "/desktop/shell/lock_enabled", "value": True})
    guest.until(lambda: guest.scene()["locked"],
                "lock screen missing")
    guest.call("/system/config", "Set", {"path": "/desktop/shell/idle_lock_sec", "value": 60})
    assert not guest.scene()["tasks"]
    queued = guest.call("/system/portal", "List")
    assert any(item["id"] == pending_id for item in queued), queued
    host.unauthorized(stream)
    guest.press("tab")
    guest.press("ret")
    time.sleep(0.2)
    assert guest.scene()["locked"] and guest.scene()["active"] is None
    queued = guest.call("/system/portal", "List")
    assert any(item["id"] == pending_id for item in queued), queued
    host.unauthorized(stream)
    guest.control("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": 16384}},
        {"type": "abs", "data": {"axis": "y", "value": 28000}},
        {"type": "btn", "data": {"down": True, "button": "left"}}]})
    time.sleep(0.1)
    guest.control("input-send-event", {"events": [
        {"type": "abs", "data": {"axis": "x", "value": 16384}},
        {"type": "abs", "data": {"axis": "y", "value": 8192}},
        {"type": "btn", "data": {"down": False, "button": "left"}}]})
    guest.until(lambda: not guest.scene()["locked"], "lock screen did not unlock")
    restored = guest.until(lambda: next((item for item in guest.call("/system/portal", "List")
                                         if item["id"] == pending_id and item["active"]), None),
                           "pending ADB request was not shown after unlock")
    assert restored["id"] == pending_id
    guest.approval()
    assert host.receive(stream)[0] == CNXN
    host.shell(stream)
    stream.close()
    guest.tcp("TcpStop")
    print("PASS lock: Allow is ignored while locked; pending ADB request authorizes after unlock", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="portal-desktop-", dir=build))
    print("logs:", output, flush=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=portal,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=portal")
    guest = Guest.__new__(Guest)
    try:
        guest.__init__(build, output, qemu_args=extra, cmdline="loglevel=6 portal_test=1")
        guest.desktop()
        geometry(guest, output)
        network(guest, output, port)
        locked(guest, output, port)
    finally:
        guest.close()
    second = output / "startup"
    second.mkdir()
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=portal,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=portal")
    startup(build, second, extra, port)
    print("portal desktop: all checks passed", flush=True)


if __name__ == "__main__":
    main()
