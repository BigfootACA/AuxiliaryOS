#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Wait for complete serial lines, QMP events or QEMU exit without polling."""

import argparse
import ctypes
import errno
import json
import os
from pathlib import Path
import re
import selectors
import socket
import struct
import sys
import time

IN_NONBLOCK = 0x800
IN_CLOEXEC = 0x80000
IN_MODIFY = 0x2
IN_ATTRIB = 0x4
IN_CLOSE_WRITE = 0x8
IN_MOVED_TO = 0x80
IN_CREATE = 0x100
IN_DELETE_SELF = 0x400
IN_MOVE_SELF = 0x800

LIBC = ctypes.CDLL(None, use_errno=True)
LIBC.inotify_init1.argtypes = [ctypes.c_int]
LIBC.inotify_init1.restype = ctypes.c_int
LIBC.inotify_add_watch.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_uint32]
LIBC.inotify_add_watch.restype = ctypes.c_int


class SerialLines:
    def __init__(self, path):
        self.path = Path(path)
        self.fd = None
        self.buffer = bytearray()

    def read_lines(self):
        if self.fd is None:
            try:
                self.fd = os.open(self.path, os.O_RDONLY | os.O_CLOEXEC)
            except FileNotFoundError:
                return []
        while True:
            try:
                data = os.read(self.fd, 65536)
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                    break
                raise
            if not data:
                break
            self.buffer.extend(data)
        lines = []
        while True:
            newline = self.buffer.find(b"\n")
            if newline < 0:
                break
            line = bytes(self.buffer[:newline])
            del self.buffer[:newline + 1]
            if line.endswith(b"\r"):
                line = line[:-1]
            lines.append(line.decode(errors="replace"))
        return lines


class Inotify:
    def __init__(self):
        self.fd = LIBC.inotify_init1(IN_NONBLOCK | IN_CLOEXEC)
        if self.fd < 0:
            error = ctypes.get_errno()
            raise OSError(error, os.strerror(error))
        self.watches = {}

    def watch(self, path, mask, tag):
        data = os.fsencode(str(path))
        wd = LIBC.inotify_add_watch(self.fd, data, mask)
        if wd < 0:
            error = ctypes.get_errno()
            raise OSError(error, os.strerror(error))
        self.watches[wd] = tag
        return wd

    def events(self):
        events = []
        while True:
            try:
                data = os.read(self.fd, 65536)
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                    break
                raise
            if not data:
                break
            offset = 0
            while offset + 16 <= len(data):
                wd, mask, _cookie, length = struct.unpack_from("iIII", data, offset)
                offset += 16
                name = os.fsdecode(data[offset:offset + length].split(b"\0", 1)[0])
                offset += length
                if wd in self.watches:
                    events.append((self.watches[wd], mask, name))
        return events

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


class QmpEvents:
    def __init__(self, path, cont_after_capabilities=False):
        self.path = Path(path)
        self.socket = None
        self.buffer = bytearray()
        self.outgoing = b''
        self.after_ready = [b'{"execute":"cont"}\n'] if cont_after_capabilities else []
        self.ready = False
        self.eof = False
        self.disabled = False
        self.sequence = 0
        self.event_records = []
        self.responses = {}
        self.next_id = 1

    def connect(self):
        if self.disabled:
            return False
        if self.socket is not None:
            return True
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(1.0)
        try:
            connection.connect(str(self.path))
        except (FileNotFoundError, ConnectionRefusedError, OSError):
            connection.close()
            return False
        connection.setblocking(False)
        self.socket = connection
        self.outgoing = b'{"execute":"qmp_capabilities"}\n'
        self.flush()
        return True

    def flush(self):
        while self.socket is not None and self.outgoing:
            try:
                sent = self.socket.send(self.outgoing)
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK,
                                   errno.EINPROGRESS, errno.EINTR):
                    return
                self.eof = True
                self.disabled = True
                return
            if sent <= 0:
                return
            self.outgoing = self.outgoing[sent:]

    def command(self, name, arguments=None):
        if self.socket is None or self.disabled:
            return None
        identifier = self.next_id
        self.next_id += 1
        message = {"execute": name, "id": identifier}
        if arguments is not None:
            message["arguments"] = arguments
        encoded = (json.dumps(message) + "\n").encode()
        if self.ready:
            self.outgoing += encoded
            self.flush()
        else:
            self.after_ready.append(encoded)
        return identifier if not self.eof else None

    def readable(self):
        events = []
        if self.socket is None:
            return events
        while True:
            try:
                data = self.socket.recv(65536)
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                    break
                self.eof = True
                self.disabled = True
                break
            if not data:
                self.eof = True
                self.disabled = True
                break
            self.buffer.extend(data)
        while True:
            newline = self.buffer.find(b"\n")
            if newline < 0:
                break
            line = bytes(self.buffer[:newline]).strip()
            del self.buffer[:newline + 1]
            if not line:
                continue
            try:
                message = json.loads(line)
            except json.JSONDecodeError:
                continue
            self.sequence += 1
            if "event" in message:
                events.append(message["event"])
                self.event_records.append((self.sequence, message["event"]))
            elif "id" in message and ("return" in message or "error" in message):
                self.responses[message["id"]] = self.sequence
            elif not self.ready and ("return" in message or "error" in message):
                self.ready = True
                self.outgoing += b"".join(self.after_ready)
                self.after_ready = []
                self.flush()
        return events

    def close(self):
        if self.socket is not None:
            self.socket.close()
            self.socket = None


class WaitFailure(Exception):
    def __init__(self, event, code):
        self.event = event
        self.code = code
        super().__init__(event)


def compile_pattern(pattern):
    try:
        return re.compile(pattern)
    except re.error as error:
        raise SystemExit(f"invalid serial pattern {pattern!r}: {error}")


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--timeout", type=float, required=True)
    parser.add_argument("--pid", type=int)
    parser.add_argument("--qmp")
    parser.add_argument("--qmp-cont", action="store_true",
                        help="send QMP cont after qmp_capabilities is acknowledged")
    parser.add_argument("--qmp-ack-checkpoint", action="store_true",
                        help="acknowledge the checkpoint with QMP stop/cont before the reset verdict")
    parser.add_argument("--all", action="store_true", help="require every declared condition")
    parser.add_argument("--exit-event", action="store_true",
                        help="treat QEMU exit as a matching alternative")
    parser.add_argument("--serial-re", nargs=2, action="append", default=[],
                        metavar=("NAME", "REGEX"))
    parser.add_argument("--serial-count", nargs=3, action="append", default=[],
                        metavar=("NAME", "REGEX", "COUNT"))
    parser.add_argument("--qmp-event", nargs=2, action="append", default=[],
                        metavar=("NAME", "EVENT"))
    parser.add_argument("--serial-re-after", nargs=3, action="append", default=[],
                        metavar=("NAME", "REGEX", "AFTER"))
    parser.add_argument("--serial-count-after", nargs=4, action="append", default=[],
                        metavar=("NAME", "REGEX", "COUNT", "AFTER"))
    parser.add_argument("--qmp-event-after", nargs=3, action="append", default=[],
                        metavar=("NAME", "EVENT", "AFTER"))
    parser.add_argument("--reset-verdict", nargs=3, action="append",
                        default=[],
                        metavar=("CHECKPOINT", "BOOT", "RESET"),
                        help="bind a reset verdict to the first boot after the checkpoint")
    args = parser.parse_args()
    requirements = {}
    for name, pattern in args.serial_re:
        requirements[name] = {"kind": "serial", "pattern": compile_pattern(pattern),
                              "count": 1, "seen": 0, "satisfied": False, "after": None}
    for name, pattern, count in args.serial_count:
        requirements[name] = {"kind": "serial", "pattern": compile_pattern(pattern),
                              "count": int(count), "seen": 0, "satisfied": False, "after": None}
    for name, event in args.qmp_event:
        requirements[name] = {"kind": "qmp", "event": event, "satisfied": False, "after": None}
    for name, pattern, after in args.serial_re_after:
        requirements[name] = {"kind": "serial", "pattern": compile_pattern(pattern),
                              "count": 1, "seen": 0, "satisfied": False, "after": after}
    for name, pattern, count, after in args.serial_count_after:
        requirements[name] = {"kind": "serial", "pattern": compile_pattern(pattern),
                              "count": int(count), "seen": 0, "satisfied": False, "after": after}
    for name, event, after in args.qmp_event_after:
        requirements[name] = {"kind": "qmp", "event": event, "satisfied": False, "after": after}
    for requirement in requirements.values():
        after = requirement.get("after")
        if after is not None and after not in requirements:
            parser.error(f"unknown --after requirement {after!r}")
    if len(args.reset_verdict) > 1:
        parser.error("only one --reset-verdict is supported")
    verdict = args.reset_verdict[0] if args.reset_verdict else None
    if verdict is not None:
        checkpoint_name, boot_name, reset_name = verdict
        if not args.all:
            parser.error("--reset-verdict requires --all")
        for label, name in (("checkpoint", checkpoint_name), ("boot", boot_name),
                            ("reset", reset_name)):
            if name not in requirements:
                parser.error(f"unknown reset verdict {label} requirement {name!r}")
        if requirements[checkpoint_name]["kind"] != "serial":
            parser.error("reset verdict checkpoint must be a serial requirement")
        if requirements[boot_name]["kind"] != "serial":
            parser.error("reset verdict boot must be a serial requirement")
        if requirements[reset_name]["kind"] != "qmp":
            parser.error("reset verdict reset must be a QMP requirement")
        if not args.qmp_ack_checkpoint:
            parser.error("--reset-verdict requires --qmp-ack-checkpoint")
    elif args.qmp_ack_checkpoint:
        parser.error("--qmp-ack-checkpoint requires --reset-verdict")
    if not requirements and not args.exit_event:
        parser.error("at least one condition is required")
    if (args.qmp_event or args.qmp_event_after or args.qmp_cont
            or args.qmp_ack_checkpoint or verdict) and not args.qmp:
        parser.error("--qmp-event requires --qmp")
    serial = SerialLines(args.serial)
    inotify = Inotify()
    selector = selectors.DefaultSelector()
    qmp = QmpEvents(args.qmp, cont_after_capabilities=args.qmp_cont) if args.qmp else None
    qmp_watch = None
    serial_watch = None
    serial_parent_watch = None
    qmp_parent_watch = None
    pidfd = None
    qmp_registered = False
    qmp_disconnected = False
    deadline = time.monotonic() + args.timeout
    try:
        serial_path = Path(args.serial)
        parent = serial_path.parent
        if serial_path.exists():
            serial_watch = inotify.watch(serial_path, IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB |
                                         IN_MOVE_SELF | IN_DELETE_SELF, "serial")
        else:
            serial_parent_watch = inotify.watch(parent, IN_CREATE | IN_MOVED_TO, "serial-parent")
        if qmp is not None:
            if qmp.path.exists():
                qmp_watch = inotify.watch(qmp.path, IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF, "qmp")
            else:
                qmp_parent_watch = inotify.watch(qmp.path.parent, IN_CREATE | IN_MOVED_TO, "qmp-parent")
        selector.register(inotify.fd, selectors.EVENT_READ, "inotify")
        if args.pid is not None:
            try:
                pidfd = os.pidfd_open(args.pid)
                selector.register(pidfd, selectors.EVENT_READ, "pidfd")
            except (AttributeError, ProcessLookupError):
                pidfd = -1
        if qmp is not None and qmp.connect():
            selector.register(qmp.socket, selectors.EVENT_READ, "qmp")
            qmp_registered = True
        finished = False
        exit_seen = pidfd == -1
        serial_seq = 0
        attempt_resolved = False
        attempt_boot_seen = False
        attempt_start_seq = None
        checkpoint_pending = False
        checkpoint_stop_id = None
        checkpoint_line = None
        boundary_id = None
        boundary_pending = False
        verdict_checkpoint = verdict[0] if verdict else None
        verdict_boot = verdict[1] if verdict else None
        verdict_reset = verdict[2] if verdict else None

        def satisfy(name, line=None):
            nonlocal finished
            requirement = requirements[name]
            if requirement["satisfied"]:
                return False
            requirement["satisfied"] = True
            print(f"EVENT={name}", flush=True)
            if line is not None:
                print(f"LINE={line}", flush=True)
            if not args.all:
                finished = True
            elif all(entry["satisfied"] for entry in requirements.values()):
                print("EVENT=all", flush=True)
                finished = True
            return True

        def start_boot_boundary():
            nonlocal boundary_id, boundary_pending
            if not verdict or not attempt_boot_seen or checkpoint_pending:
                return
            if boundary_pending or attempt_resolved:
                return
            if qmp is None:
                raise WaitFailure("qmp-disconnected", 4)
            boundary_id = qmp.command("query-status")
            if boundary_id is None:
                raise WaitFailure("qmp-disconnected", 4)
            boundary_pending = True

        def process_serial():
            nonlocal serial_seq, checkpoint_pending, checkpoint_stop_id, checkpoint_line
            nonlocal attempt_boot_seen
            for line in serial.read_lines():
                serial_seq += 1
                for name, requirement in requirements.items():
                    if requirement["kind"] != "serial":
                        continue
                    if verdict and name == verdict_checkpoint:
                        if not requirement["pattern"].search(line):
                            continue
                        if requirement["satisfied"] or checkpoint_pending:
                            if not attempt_resolved:
                                raise WaitFailure("second-attempt", 6)
                            continue
                        requirement["seen"] = 1
                        requirement["seq"] = serial_seq
                        checkpoint_pending = True
                        checkpoint_line = line
                        checkpoint_stop_id = qmp.command("stop") if qmp is not None else None
                        if checkpoint_stop_id is None:
                            raise WaitFailure("qmp-disconnected", 4)
                        continue
                    if verdict and name == verdict_boot:
                        if requirement["satisfied"] or attempt_boot_seen:
                            continue
                        trigger = requirements[verdict_checkpoint]
                        if not (trigger["satisfied"] or checkpoint_pending):
                            continue
                        if serial_seq <= trigger.get("seq", 0):
                            continue
                        if not requirement["pattern"].search(line):
                            continue
                        requirement["seen"] = requirement["count"]
                        requirement["seq"] = serial_seq
                        attempt_boot_seen = True
                        start_boot_boundary()
                        continue
                    if verdict and name == verdict_reset:
                        continue
                    if requirement["satisfied"]:
                        continue
                    after = requirement.get("after")
                    if after is not None:
                        trigger = requirements[after]
                        if not trigger["satisfied"] or serial_seq <= trigger.get("seq", 0):
                            continue
                    if not requirement["pattern"].search(line):
                        continue
                    requirement["seen"] += 1
                    if requirement["seen"] >= requirement["count"]:
                        requirement["seq"] = serial_seq
                        satisfy(name, line)
                        if finished:
                            return

        def process_qmp():
            nonlocal qmp_registered, qmp_disconnected
            nonlocal attempt_resolved, attempt_start_seq, boundary_id, boundary_pending
            nonlocal checkpoint_pending, checkpoint_stop_id, checkpoint_line
            if finished:
                return
            sock = qmp.socket
            if not qmp_registered and qmp.connect():
                selector.register(qmp.socket, selectors.EVENT_READ, "qmp")
                qmp_registered = True
                sock = qmp.socket
            if not qmp_registered:
                return
            events = qmp.readable()
            for event in events:
                for name, requirement in requirements.items():
                    if requirement["kind"] != "qmp" or requirement["satisfied"]:
                        continue
                    if verdict and name == verdict_reset:
                        continue
                    after = requirement.get("after")
                    if after is not None and not requirements[after]["satisfied"]:
                        continue
                    if requirement["event"] == event:
                        satisfy(name)
                        if finished:
                            return
            if verdict and checkpoint_pending and checkpoint_stop_id in qmp.responses:
                process_serial()
                if finished:
                    return
                attempt_start_seq = qmp.responses[checkpoint_stop_id]
                checkpoint_pending = False
                checkpoint_stop_id = None
                satisfy(verdict_checkpoint, checkpoint_line)
                checkpoint_line = None
                if finished:
                    return
                if qmp.command("cont") is None:
                    raise WaitFailure("qmp-disconnected", 4)
                start_boot_boundary()
                if finished:
                    return
            if verdict and boundary_pending and boundary_id in qmp.responses:
                process_serial()
                if finished:
                    return
                boundary_seq = qmp.responses[boundary_id]
                valid = attempt_start_seq is not None and any(
                    event == requirements[verdict_reset]["event"]
                    and attempt_start_seq < sequence < boundary_seq
                    for sequence, event in qmp.event_records
                )
                boundary_pending = False
                boundary_id = None
                if not valid:
                    raise WaitFailure("missing-reset", 5)
                attempt_resolved = True
                satisfy(verdict_reset)
                if not finished:
                    satisfy(verdict_boot)
                if finished:
                    return
            if qmp.eof:
                if sock is not None:
                    try:
                        selector.unregister(sock)
                    except (KeyError, ValueError):
                        pass
                qmp.close()
                qmp_registered = False
                qmp_disconnected = True

        def qmp_outstanding():
            if not qmp_disconnected:
                return False
            if verdict and not attempt_resolved:
                return True
            return any(
                requirement["kind"] == "qmp" and not requirement["satisfied"]
                for requirement in requirements.values()
            )

        process_serial()
        if qmp is not None:
            process_qmp()
        if not finished and qmp_outstanding():
            print("EVENT=qmp-disconnected", file=sys.stderr)
            return 4
        if not finished and exit_seen:
            if args.exit_event and not args.all:
                print("EVENT=exit", flush=True)
                return 0
            print("EVENT=exit", file=sys.stderr)
            return 3
        while not finished:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                print("EVENT=timeout", file=sys.stderr)
                return 124
            selected = selector.select(timeout=remaining)
            if not selected:
                continue
            qmp_ready = False
            for key, _mask in selected:
                if key.data == "qmp":
                    qmp_ready = True
                    continue
                if key.data == "inotify":
                    for tag, mask, name in inotify.events():
                        if tag == "serial-parent" and name == serial_path.name:
                            if serial_watch is None:
                                serial_watch = inotify.watch(serial_path,
                                    IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF,
                                    "serial")
                        elif tag == "serial":
                            if mask & (IN_DELETE_SELF | IN_MOVE_SELF) and serial_watch is not None:
                                serial_watch = None
                        elif tag == "qmp-parent" and name == qmp.path.name and qmp is not None:
                            if qmp_watch is None:
                                qmp_watch = inotify.watch(qmp.path,
                                    IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF, "qmp")
                        elif tag == "qmp":
                            pass
                    process_serial()
                    if finished:
                        break
                elif key.data == "pidfd":
                    exit_seen = True
                    try:
                        selector.unregister(key.fileobj)
                    except KeyError:
                        pass
                    os.close(pidfd)
                    pidfd = None
                    process_serial()
                    if finished:
                        break
            if finished:
                break
            if qmp is not None and (qmp_ready or not qmp_registered):
                process_qmp()
                if finished:
                    break
                if qmp_outstanding():
                    print("EVENT=qmp-disconnected", file=sys.stderr)
                    return 4
            if exit_seen:
                process_serial()
                if finished:
                    break
                if args.exit_event and not args.all:
                    print("EVENT=exit", flush=True)
                    return 0
                print("EVENT=exit", file=sys.stderr)
                return 3
        return 0
    except WaitFailure as failure:
        print(f"EVENT={failure.event}", file=sys.stderr, flush=True)
        return failure.code
    finally:
        if qmp_registered:
            try:
                selector.unregister(qmp.socket)
            except (KeyError, ValueError):
                pass
        if qmp is not None:
            qmp.close()
        if pidfd is not None and pidfd >= 0:
            try:
                selector.unregister(pidfd)
            except KeyError:
                pass
            os.close(pidfd)
        selector.close()
        inotify.close()
        if serial.fd is not None:
            os.close(serial.fd)


if __name__ == "__main__":
    sys.exit(run())
