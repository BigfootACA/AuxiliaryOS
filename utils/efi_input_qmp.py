#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Deliver bounded, acknowledged physical input events to the EFI test VM."""

import json
import socket
import time
from pathlib import Path


class EfiInputQmp:
    def __init__(self, path):
        self.path = path
        self.connection = None
        self.buffer = b""
        self.identifier = 0

    def _message(self, deadline):
        while time.monotonic() < deadline:
            if b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                if line.strip():
                    return json.loads(line)
                continue
            try:
                chunk = self.connection.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise RuntimeError("QMP disconnected before acknowledging input")
            self.buffer += chunk
        raise RuntimeError("QMP response timed out")

    def _connect(self):
        if self.connection is not None:
            return
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(0.1)
        deadline = time.monotonic() + 5
        while True:
            try:
                connection.connect(self.path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.monotonic() >= deadline:
                    connection.close()
                    raise RuntimeError("QMP socket did not become available") from None
                time.sleep(0.01)
        self.connection = connection
        greeting = self._message(deadline)
        if "QMP" not in greeting:
            raise RuntimeError(f"invalid QMP greeting: {greeting}")
        self.command("qmp_capabilities")

    def command(self, name, arguments=None):
        if self.connection is None:
            self._connect()
        self.identifier += 1
        identifier = self.identifier
        request = {"execute": name, "id": identifier}
        if arguments is not None:
            request["arguments"] = arguments
        self.connection.sendall(json.dumps(request).encode("utf-8") + b"\r\n")
        deadline = time.monotonic() + 5
        while True:
            try:
                reply = self._message(deadline)
            except RuntimeError as error:
                raise RuntimeError(f"QMP {name} (id {identifier}): {error}") from error
            if reply.get("id") != identifier:
                continue
            if "error" in reply:
                raise RuntimeError(f"QMP {name} failed: {reply['error']}")
            if "return" not in reply:
                raise RuntimeError(f"invalid QMP {name} response: {reply}")
            return reply["return"]

    def _pointer(self, absolute):
        candidates = self.command("query-mice")
        selected = [entry for entry in candidates if bool(entry["absolute"]) == absolute and "virtio" in entry["name"].lower()]
        if len(selected) != 1:
            raise RuntimeError(f"expected one VirtIO {'tablet' if absolute else 'mouse'}: {candidates}")
        self.command("human-monitor-command", {"command-line": f"mouse_set {selected[0]['index']}"})
        active = self.command("query-mice")
        if not any(entry["index"] == selected[0]["index"] and entry["current"] for entry in active):
            raise RuntimeError(f"QMP pointer selection did not take effect: {active}")

    @staticmethod
    def _key(code, down):
        return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": code}}}

    @staticmethod
    def _button(code, down):
        return {"type": "btn", "data": {"down": down, "button": code}}

    @staticmethod
    def _move(kind, axis, value):
        return {"type": kind, "data": {"axis": axis, "value": value}}

    def _events(self, events):
        self.command("input-send-event", {"events": events})

    def _chord(self, *keys):
        self._events([self._key(key, True) for key in keys])
        self._events([self._key(key, False) for key in reversed(keys)])

    def inject(self, gate):
        if gate == b"EFI keyboard input ready":
            self._chord("shift", "a")
            self._chord("up")
            self._chord("f12")
        elif gate == b"EFI keyboard notify ready":
            self._events([self._key("b", True), self._key("b", False)])
        elif gate == b"EFI keyboard modifier input ready":
            self._events([self._key("ctrl", True)])
            self._events([self._key("ctrl", False)])
        elif gate == b"EFI keyboard layout ready":
            for keys in (("a",), ("shift", "a"), ("alt_r", "a"), ("shift", "alt_r", "a"),
                         ("apostrophe",), ("e",), ("apostrophe",), ("b",), ("kp_1",),
                         ("up",), ("apostrophe",)):
                self._chord(*keys)
        elif gate == b"EFI keyboard layout switched":
            for key in ("e", "a", "kp_1"):
                self._chord(key)
        elif gate == b"EFI relative input ready":
            self._pointer(False)
            self._events([
                self._move("rel", "x", 7), self._move("rel", "y", -3),
                self._button("wheel-up", True), self._button("wheel-up", False), self._button("left", True),
            ])
            self._events([self._button("left", False)])
        elif gate == b"EFI absolute input ready":
            self._pointer(True)
            self._events([self._move("abs", "x", 10000), self._move("abs", "y", 20000), self._button("left", True)])
            self._events([self._button("left", False)])
        elif gate == b"EFI standard keyboard input ready":
            self._events([self._key("ret", True), self._key("ret", False)])
        elif gate == b"EFI FormBrowser2 edit ready":
            sequence = ("kp_add", "down", "spc", "down", "right", "down", "a", "b", "down", "x", "y", "down",
                "ret", "down", "ret", "f10")
            self._events([event for code in sequence for event in (self._key(code, True), self._key(code, False))])
        elif gate == b"EFI FormBrowser2 defaults ready":
            self._events([self._key("f9", True), self._key("f9", False)])
            self._events([self._key("f10", True), self._key("f10", False)])
        elif gate == b"EFI FormBrowser2 cancel ready":
            self._events([self._key("kp_add", True), self._key("kp_add", False)])
            self._events([self._key("esc", True), self._key("esc", False)])
        elif gate == b"EFI HII popup OK ready":
            self._events([self._key("ret", True), self._key("ret", False)])
        elif gate == b"EFI HII popup cancel ready":
            self._events([self._key("right", True), self._key("right", False)])
            self._events([self._key("ret", True), self._key("ret", False)])
        elif gate == b"EFI HII popup yes ready":
            self._events([self._key("y", True), self._key("y", False)])
        elif gate == b"EFI HII popup yes-no-cancel ready":
            self._events([self._key("n", True), self._key("n", False)])
        elif gate == b"EFI HII popup esc ready":
            self._events([self._key("esc", True), self._key("esc", False)])
        elif gate == b"EFI HII popup esc no-cancel ready":
            self._events([self._key("esc", True), self._key("esc", False)])
            self._events([self._key("n", True), self._key("n", False)])
        elif gate == b"EFI HII popup o ready":
            self._events([self._key("o", True), self._key("o", False)])
        elif gate == b"EFI HII popup stale ready":
            self._events([self._key("y", True), self._key("y", False)])
        elif gate == b"EFI HII popup stale arrived":
            self._events([self._key("n", True), self._key("n", False)])
        elif gate == b"EFI HII popup bottom ready":
            for code in ("left", "left", "ret"):
                self._events([self._key(code, True), self._key(code, False)])
        elif gate == b"EFI HII popup nav ready":
            for code in ("left", "left", "ret"):
                self._events([self._key(code, True), self._key(code, False)])
        elif gate == b"EFI HII popup changing form ready":
            self._events([self._key("kp_add", True), self._key("kp_add", False)])
        elif gate == b"EFI HII popup changing ready":
            self._events([self._key("y", True), self._key("y", False)])
        elif gate == b"EFI HII popup changing closed":
            self._events([self._key("esc", True), self._key("esc", False)])
        elif gate == b"EFI GOP scanout ready":
            self._framebuffer()
            self._events([self._key("ret", True), self._key("ret", False)])
        else:
            raise RuntimeError(f"unknown physical input checkpoint: {gate!r}")

    def _framebuffer(self):
        target = Path(self.path).with_suffix(".ppm").resolve()
        deadline = time.monotonic() + 3
        actual = None
        while time.monotonic() < deadline:
            self.command("screendump", {"filename": str(target), "format": "ppm"})
            data = target.read_bytes()
            position = 0
            tokens = []
            while len(tokens) < 4:
                while position < len(data) and data[position] in b" \t\r\n":
                    position += 1
                if position < len(data) and data[position] == ord("#"):
                    position = data.index(b"\n", position) + 1
                    continue
                end = position
                while end < len(data) and data[end] not in b" \t\r\n":
                    end += 1
                tokens.append(data[position:end])
                position = end
            if tokens[0] != b"P6" or tokens[3] != b"255":
                raise RuntimeError(f"unexpected QMP framebuffer format: {tokens}")
            width, height = int(tokens[1]), int(tokens[2])
            position += 2 if data[position:position + 2] == b"\r\n" else 1
            if width < 32 or height < 32 or len(data) - position != width * height * 3:
                raise RuntimeError(f"invalid QMP framebuffer dimensions: {width}x{height}")
            offset = position + (10 * width + 10) * 3
            actual = tuple(data[offset:offset + 3])
            if actual == (17, 201, 83):
                return
            time.sleep(0.05)
        raise RuntimeError(f"direct EFI framebuffer stores did not reach host scanout: RGB {actual}")

    def close(self):
        if self.connection is not None:
            self.connection.close()
            self.connection = None
