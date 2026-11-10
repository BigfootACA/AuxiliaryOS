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

    def windows(self, system=True):
        for _ in Wait("window manager List succeeds").poll(self.wait_diagnostics):
            try:
                return self.call("/desktop/wm/0", "List", {"system": system})
            except RuntimeError as error:
                if "TryAgain" not in str(error):
                    raise

    def until(self, predicate, what):
        value = None
        for _ in Wait(what).poll(lambda: {"value": value, **self.wait_diagnostics()}):
            value = predicate()
            if value:
                return value
            self.command("true")

    def modal(self):
        return next((w for w in self.windows() if w["title"] == "System request" and w["flags"] & 1), None)

    def capture_modal(self, output, name):
        modal = self.modal()
        if not modal or modal["frame"] < 2:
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
        self.fingerprint = hashlib.md5(raw).hexdigest().upper()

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
        assert reply[0:2] == (AUTH, 1) and reply[3] == token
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
        self.send(stream, OPEN, 1, 0, b"shell:id\0")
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
        assert b"uid=0" in output, output


def geometry(guest, output):
    guest.command("calculator >/var/portal-calculator 2>&1 &")
    calculator = guest.until(lambda: next((w for w in guest.windows(False) if w["title"] == "Calculator"), None),
                             "calculator missing")
    guest.call("/desktop/wm/0", "Activate", {"id": calculator["id"]})
    for mode in ("desktop", "mobile"):
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        modal = guest.question(mode)
        assert (modal["x"], modal["y"], modal["width"], modal["height"]) == (0, 0, 1024, 768), modal
        assert not any(w["title"] == "System request" for w in guest.windows(False))
        guest.call("/desktop/wm/0", "Activate", {"id": calculator["id"]})
        modal = guest.until(lambda: (w if (w := guest.modal()) and w["flags"] & 2 else None), "modal lost focus")
        guest.call("/system/config", "Set", {
            "path": "/desktop/shell/mode", "value": "mobile" if mode == "desktop" else "desktop"
        })
        guest.until(lambda: (w if (w := guest.modal()) and
                             (w["x"], w["y"], w["width"], w["height"]) ==
                             (0, 0, 1024, 768) else None), "modal geometry changed with shell layout")
        guest.call("/system/config", "Set", {"path": "/desktop/shell/mode", "value": mode})
        guest.until(lambda: (w if (w := guest.modal()) and
                             (w["x"], w["y"], w["width"], w["height"]) ==
                             (0, 0, 1024, 768) else None), "modal geometry failed to recenter")
        guest.press("ctrl", True)
        guest.press("alt", True)
        guest.press("right")
        guest.press("alt", False)
        guest.press("ctrl", False)
        guest.click(75, 15)
        assert guest.modal()["id"] == modal["id"]
        assert guest.modal()["desktop"] == modal["desktop"]
        guest.until(lambda: guest.capture_modal(output, mode), "modal was not drawn on the output")
        guest.press("esc")
        guest.until(lambda: not guest.modal(), "Escape did not answer modal")
        guest.until(lambda: '"reason":"choice"' in guest.command("cat /var/portal-answer"),
                    "Escape did not return a user choice")
        guest.until(lambda: any(w["id"] == calculator["id"] and w["flags"] & 2 for w in guest.windows()),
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
    host.send(stream, OPEN, 2, 0, b"shell:busctl call /kernel/adb TcpStop\0")
    guest.until(lambda: not guest.get("/kernel/adb", "Tcp")["enabled"], "TCP self-stop did not complete")
    stream.close()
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
    guest.until(lambda: not guest.modal(), "TCP stop left pending authorization")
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


def locked(guest, output):
    guest.call("/system/config", "Set", {"path": "/desktop/shell/idle_lock_sec", "value": 1})
    guest.call("/system/config", "Set", {"path": "/desktop/shell/lock_enabled", "value": True})
    guest.question("lock transition")
    guest.until(lambda: any(w["title"] == "Lock Screen" and w["flags"] & 1 for w in guest.windows()),
                "lock screen missing")
    assert guest.modal()["flags"] & 2
    guest.press("esc")
    guest.until(lambda: not guest.modal(), "modal did not close over lock")
    guest.until(lambda: any(w["title"] == "Lock Screen" and w["flags"] & 3 == 3 for w in guest.windows()),
                "modal did not return keyboard to lock")
    guest.question("already locked")
    guest.until(lambda: guest.capture_modal(output, "locked"), "modal was not drawn over the lock screen")
    guest.press("esc")
    guest.until(lambda: not guest.modal(), "locked request stayed open")
    assert any(w["title"] == "Lock Screen" and w["flags"] & 3 == 3 for w in guest.windows())
    print("PASS lock: modal above lock, closing preserves lock and restores keyboard", flush=True)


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
        guest.__init__(build, output, qemu_args=extra)
        guest.desktop()
        geometry(guest, output)
        network(guest, output, port)
        locked(guest, output)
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
