#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Finite condition waits with stateful failure diagnostics."""

import math
import json
import inspect
import os
import socket
import subprocess
import re
import shlex
import shutil
import time

SHELL_FAULT = re.compile(r"\(desktop-shell\) faulted at[^\r\n]*")
# Below the guest UART's 256 byte receive ring, which drops what it cannot hold.
SERIAL_BURST = 192


def condition_name(predicate):
    try:
        return " ".join(inspect.getsource(predicate).split())[:240]
    except (OSError, TypeError):
        return getattr(predicate, "__qualname__", repr(predicate))


class Wait:
    def __init__(self, condition, timeout=None):
        # Largest measured ktest group83s; individual operations are shorter.
        self.limit = float(os.environ.get("TEST_WAIT_TIMEOUT", "300")
                           if timeout is None else timeout)
        if not math.isfinite(self.limit) or self.limit <= 0:
            raise ValueError(f"invalid finite wait bound for {condition}: {self.limit}")
        self.condition = condition
        self.started = time.monotonic()
        self.deadline = self.started + self.limit
        self.last = None

    def fail(self, state=None):
        if state is not None:
            self.last = state
        raise TimeoutError(f"waiting for {self.condition}; last state={self.last!r}; "
                           f"elapsed={time.monotonic() - self.started:.3f}s limit={self.limit}s")

    def check(self, state=None):
        if state is not None:
            self.last = state
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            self.fail()
        return remaining

    def poll(self, state):
        while True:
            self.check(state())
            yield self


def read_line(stream, connection, wait, state):
    line = bytearray()
    while not line.endswith(b"\n"):
        last = {**state(), "received_bytes": len(line)}
        connection.settimeout(wait.check(last))
        try:
            part = stream.read(1)
        except (TimeoutError, socket.timeout):
            wait.fail(last)
        if not part:
            raise EOFError(f"waiting for {wait.condition}; last state={last!r}; channel closed")
        line.extend(part)
    return bytes(line)


def recv_exact(connection, length, wait, state):
    data = bytearray()
    while len(data) < length:
        last = {**state(), "received_bytes": len(data), "expected_bytes": length}
        connection.settimeout(wait.check(last))
        try:
            part = connection.recv(length - len(data))
        except (TimeoutError, socket.timeout):
            wait.fail(last)
        if not part:
            raise EOFError(f"waiting for {wait.condition}; last state={last!r}; peer closed")
        data.extend(part)
    return bytes(data)


def wait_process(process, condition, timeout=None):
    wait = Wait(condition, timeout)
    state = {"pid": process.pid, "returncode": process.poll()}
    try:
        result = process.wait(timeout=wait.check(state))
    except subprocess.TimeoutExpired:
        wait.fail({"pid": process.pid, "returncode": process.poll()})
    if getattr(process, "test_guard_expired", False):
        raise AssertionError(f"waiting for {condition}; last state=external guest watchdog expired, "
                             f"pid={process.pid} returncode={result}")
    return result


def wait_thread(thread, condition, state, timeout=None):
    wait = Wait(condition, timeout)
    while thread.is_alive():
        thread.join(timeout=min(0.1, wait.check(state())))


class GuestWaitMixin:
    def wait_diagnostics(self):
        process = getattr(self, "process", None)
        return {"pid": getattr(process, "pid", None),
                "returncode": process.poll() if process else None,
                "guard_expired": getattr(process, "test_guard_expired", False),
                "settings_pid": getattr(self, "settings_pid", None),
                "supervisor_pid": getattr(self, "supervisor_pid", None),
                "assistive_pids": getattr(self, "assistive_pids", None),
                "console_tail": getattr(self, "history", "")[-1024:],
                **getattr(self, "wait_details", {})}

    def check_running(self):
        state = self.wait_diagnostics()
        if state["guard_expired"]:
            raise AssertionError(f"external guest watchdog expired; last state={state!r}")
        if state["returncode"] is not None:
            raise RuntimeError(f"guest exited before condition completed; last state={state!r}")
        if getattr(self, "record_error", None) is not None:
            raise RuntimeError(f"console recording failed: {self.record_error}; last state={state!r}")
        reader = getattr(self, "reader", None)
        if reader is not None and not reader.is_alive():
            raise RuntimeError(f"console reader stopped; last state={state!r}")

    def close(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        # The reader ends by itself once QEMU is gone, with the last of the console.
        if self.reader:
            wait_thread(self.reader, "console reader stops during cleanup", self.wait_diagnostics)
        self.stopping.set()
        if self.serial:
            self.serial.close()
        if self.qmp:
            self.qmp.close()
        if getattr(self, "qmp_connection", None):
            self.qmp_connection.close()
        if self.transcript:
            self.transcript.close()
        if self.sockets:
            shutil.rmtree(self.sockets, ignore_errors=True)
        # The session starts a crashed shell again, so the test itself may have passed over it.
        fault = SHELL_FAULT.search(self.history)
        if fault:
            raise AssertionError(f"the desktop shell crashed: {fault[0]}")

    def connect(self, name):
        path = self.sockets / name
        for wait in Wait(f"QEMU socket {path}").poll(self.wait_diagnostics):
            self.check_running()
            connection = socket.socket(socket.AF_UNIX)
            connection.settimeout(wait.check(self.wait_diagnostics()))
            try:
                connection.connect(str(path))
                return connection
            except (FileNotFoundError, ConnectionRefusedError):
                connection.close()
                time.sleep(0.05)
            except TimeoutError:
                connection.close()
                wait.fail(self.wait_diagnostics())

    def open_qmp(self):
        self.qmp_connection = self.connect("qmp")
        self.qmp = self.qmp_connection.makefile("rwb", buffering=0)
        self.qmp_sequence = 0
        wait = Wait("QMP greeting")
        greeting = json.loads(read_line(self.qmp, self.qmp_connection, wait, self.wait_diagnostics))
        if "QMP" not in greeting:
            raise RuntimeError(f"invalid QMP greeting; last state={greeting!r}")
        self.control("qmp_capabilities")

    def control(self, command, arguments=None, timeout=None):
        self.qmp_sequence += 1
        identifier = self.qmp_sequence
        request = {"execute": command, "id": identifier}
        if arguments is not None:
            request["arguments"] = arguments
        wait = Wait(f"QMP {command} reply id={identifier}", timeout)
        self.qmp_connection.settimeout(wait.check(self.wait_diagnostics()))
        try:
            self.qmp_connection.sendall(json.dumps(request).encode() + b"\n")
        except TimeoutError:
            wait.fail({**self.wait_diagnostics(), "phase": "send request"})
        response = None
        state = lambda: {**self.wait_diagnostics(), "last_qmp_response": response}
        while True:
            response = json.loads(read_line(self.qmp, self.qmp_connection, wait, state))
            wait.last = {**self.wait_diagnostics(), "response": response}
            if response.get("id") != identifier:
                wait.check()
                continue
            if "error" in response:
                raise RuntimeError(response)
            if "return" in response:
                return response["return"]

    def wait_log(self, text, start=0):
        for _ in Wait(f"console text {text!r}").poll(self.wait_diagnostics):
            found = self.history.find(text, start)
            if found >= 0:
                return found + len(text)
            self.check_running()
            time.sleep(0.05)

    def send_command(self, wire, start, wait):
        """Send in bursts, each echoed by the guest before the next one."""
        echoed = 0
        for offset in range(0, len(wire), SERIAL_BURST):
            burst = wire[offset:offset + SERIAL_BURST]
            self.serial.settimeout(wait.check(self.wait_diagnostics()))
            try:
                self.serial.sendall(burst)
            except TimeoutError:
                wait.fail({**self.wait_diagnostics(), "phase": "send command",
                           "bytes": len(wire)})
            if offset + SERIAL_BURST >= len(wire):
                return
            text = burst.rstrip(b"\n")
            tail = text.rsplit(b"\n", 1)[-1][-16:].decode(errors="ignore")
            # Repeated input must not pass for the echo of this burst.
            earliest = echoed + max(0, len(text.decode(errors="ignore")) - len(tail))
            for _ in wait.poll(self.wait_diagnostics):
                received = self.history[start:]
                filtering = getattr(self, "COMMAND_FILTER", None)
                if filtering is not None:
                    received = filtering.sub("", received)
                found = received.find(tail, earliest)
                if found >= 0:
                    echoed = found + len(tail)
                    break
                self.check_running()
                time.sleep(0.02)

    def command(self, command, timeout=None):
        self.check_running()
        self.sequence += 1
        marker = f"__{self.COMMAND_PREFIX}_{self.sequence}__"
        start = len(self.history)
        separator = " " if command.endswith("&") else "; "
        wire = f"{command}{separator}echo {marker}:$?\n".encode()
        wait = Wait(f"command completion {marker}: {command.split()[0]}", timeout)
        self.send_command(wire, start, wait)
        pattern = re.compile(marker + r":(\d+)(?=\D)")
        for _ in wait.poll(self.wait_diagnostics):
            result = self.history[start:]
            filtering = getattr(self, "COMMAND_FILTER", None)
            if filtering is not None:
                result = filtering.sub("", result)
            match = pattern.search(result)
            if match:
                if int(match[1]):
                    raise RuntimeError(result)
                return result
            self.check_running()
            time.sleep(0.02)

    def call(self, path, method, value=None):
        args = "" if value is None else " " + shlex.quote(json.dumps(value))
        result = self.command(f"busctl --json --timeout 300000 call {path} {method}{args}")
        for line in result.splitlines():
            if line.startswith('{"status":'):
                reply = json.loads(line)
                if reply.get("status", 0) < 0 or "value" not in reply:
                    raise RuntimeError(reply)
                return reply["value"]
        raise RuntimeError(result)
