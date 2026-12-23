#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require actual EFI EBS, saved firmware MMU activation and independent RS."""

import argparse
import ctypes
import errno
import json
import os
import re
import select
import selectors
import signal
import socket
import struct
import subprocess
import time
from pathlib import Path
from handoff_diagnostics import capture_handoff
from handoff_observer import HandoffObserver, capture_failure

FAULT_MAGIC = 0x544c465452585541
WFE_INSTRUCTION = 0xd503205f
SELF_BRANCH = 0x17ffffff
RETAINED_VECTORS_OFFSET = 0x1800
IN_NONBLOCK = 0x800
IN_CLOEXEC = 0x80000
IN_ATTRIB = 0x4
IN_MOVED_TO = 0x80
IN_CREATE = 0x100
IN_DELETE_SELF = 0x400
IN_MOVE_SELF = 0x800

LIBC = ctypes.CDLL(None, use_errno=True)
LIBC.inotify_init1.argtypes = [ctypes.c_int]
LIBC.inotify_init1.restype = ctypes.c_int
LIBC.inotify_add_watch.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_uint32]
LIBC.inotify_add_watch.restype = ctypes.c_int


class Inotify:
    def __init__(self, path, mask):
        self.fd = LIBC.inotify_init1(IN_NONBLOCK | IN_CLOEXEC)
        if self.fd < 0:
            error = ctypes.get_errno()
            raise OSError(error, os.strerror(error))
        wd = LIBC.inotify_add_watch(self.fd, os.fsencode(str(path)), mask)
        if wd < 0:
            error = ctypes.get_errno()
            os.close(self.fd)
            self.fd = None
            raise OSError(error, os.strerror(error))

    def drain(self):
        while True:
            try:
                if not os.read(self.fd, 65536):
                    return
            except OSError as error:
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                    return
                raise

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


def accel_fault_timeout(command):
    accel = None
    for index, arg in enumerate(command):
        if arg == "-accel" and index + 1 < len(command):
            accel = command[index + 1]
        elif arg.startswith("-accel="):
            accel = arg.split("=", 1)[1]
    if accel == "kvm":
        return 30.0
    if accel == "tcg":
        return 240.0
    return 60.0


def gdb_word(text, address):
    # QEMU 11 no longer pads the addresses xp prints
    match = re.search(rf"^(?:0x)?0*{address:x}:\s+0x([0-9a-fA-F]+)", text, re.MULTILINE)
    return int(match[1], 16) if match else None


def context_result(output, runtime_id):
    pattern = (
        rb"Runtime " + runtime_id.encode() + rb" generation \d+: EFI_STATUS=(0x[0-9a-fA-F]+)"
        rb" valid=(\d+) exit=(-?\d+)\r?\n"
    )
    returned = re.search(pattern, output)
    if not returned:
        return None
    completed = (int(returned[1], 16), int(returned[2]), int(returned[3])) == (0, 1, 0)
    markers = (b"EFI_EL2_BANKS_PASS:", b"EFI_HVC_BOOT_EXIT_CONTEXT_PASS:")
    return completed and all(marker in output for marker in markers)


def qmp_path_from_command(command):
    for index, arg in enumerate(command):
        value = None
        if arg == "-qmp" and index + 1 < len(command):
            value = command[index + 1]
        elif arg.startswith("-qmp="):
            value = arg.split("=", 1)[1]
        if value is None or not value.startswith("unix:"):
            continue
        path = value[len("unix:"):].split(",", 1)[0]
        if path:
            return path
    return None


def retained_blob_from_elf(path):
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise RuntimeError(f"{path} is not a little-endian ELF64 file")
    section_offset = struct.unpack_from("<Q", data, 40)[0]
    section_size = struct.unpack_from("<H", data, 58)[0]
    section_count = struct.unpack_from("<H", data, 60)[0]
    program_offset = struct.unpack_from("<Q", data, 32)[0]
    program_size = struct.unpack_from("<H", data, 54)[0]
    program_count = struct.unpack_from("<H", data, 56)[0]
    sections = []
    for index in range(section_count):
        offset = section_offset + index * section_size
        sections.append(struct.unpack_from("<IIQQQQIIQQ", data, offset))
    symbols = {}
    for section in sections:
        if section[1] != 2:
            continue
        strings = sections[section[6]]
        string_data = data[strings[4]:strings[4] + strings[5]]
        for offset in range(section[4], section[4] + section[5], section[9] or 24):
            name_index, _info, _other, _section, value, _size = struct.unpack_from("<IBBHQQ", data, offset)
            name = string_data[name_index:].split(b"\0", 1)[0]
            if name in (b"efi_retained_blob_start", b"efi_retained_blob_end"):
                symbols[name] = value
    if len(symbols) != 2:
        raise RuntimeError(f"missing retained blob symbols in {path}")
    def file_offset(address):
        for index in range(program_count):
            offset = program_offset + index * program_size
            kind, _flags, p_offset, vaddr, _paddr, filesz, memsz, _align = struct.unpack_from(
                "<IIQQQQQQ", data, offset
            )
            if kind == 1 and vaddr <= address < vaddr + memsz:
                return p_offset + address - vaddr
        raise RuntimeError(f"retained blob address {address:#x} is outside {path} load segments")
    start = file_offset(symbols[b"efi_retained_blob_start"])
    end = file_offset(symbols[b"efi_retained_blob_end"])
    return data[start:end]


def retained_park_offset(data):
    pattern = struct.pack("<II", WFE_INSTRUCTION, SELF_BRANCH)
    hits = [
        offset for offset in range(0x1000, 0x1800 - 7, 4)
        if data[offset:offset + 8] == pattern
    ]
    if len(hits) != 1:
        raise RuntimeError(f"expected one retained terminal loop, found {hits}")
    return hits[0] - RETAINED_VECTORS_OFFSET


def is_park_loop(pc, word, wfe):
    if pc is None or word is None:
        return False
    if pc == wfe and word == WFE_INSTRUCTION:
        return True
    return pc == wfe + 4 and word == SELF_BRANCH


class SerialStream:
    def __init__(self):
        self.data = bytearray()
        self.lines = []
        self.partial = bytearray()

    def append(self, data):
        self.data.extend(data)
        self.partial.extend(data)
        while True:
            newline = self.partial.find(b"\n")
            if newline < 0:
                break
            self.lines.append(bytes(self.partial[:newline + 1]))
            del self.partial[:newline + 1]

    def find_line(self, pattern, start=0):
        for index in range(start, len(self.lines)):
            match = pattern.search(self.lines[index])
            if match:
                return index, match
        return None

    def fatal(self):
        for line in self.lines:
            match = re.search(rb"FAIL:[^\r\n]*", line)
            if match:
                return match[0].decode(errors="replace").strip()
            if b"PANIC:" in line or b"Unexpected kernel behavior" in line:
                return line.decode(errors="replace").strip()
        partial = bytes(self.partial)
        match = re.search(rb"FAIL:[^\r\n]*", partial)
        if match:
            return match[0].decode(errors="replace").strip()
        if b"PANIC:" in partial or b"Unexpected kernel behavior" in partial:
            return partial.decode(errors="replace").strip()
        return None

    def fatal_complete(self):
        """Whether the guest has printed all of what fatal() found, for a panic up to its last line."""
        panicked = False
        for line in self.lines:
            panicked = panicked or b"PANIC:" in line
            if panicked and re.search(rb"reboot in \d+ seconds|freeze cpu\.\.\.", line):
                return True
        return not panicked and re.search(
            rb"FAIL:|PANIC:|Unexpected kernel behavior", bytes(self.partial)
        ) is None


class QmpMonitor:
    def __init__(self, path, cont_after_capabilities=False):
        self.path = Path(path)
        self.socket = None
        self.buffer = bytearray()
        self.events = []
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
                if error.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                    return
                self.eof = True
                self.disabled = True
                return
            if sent <= 0:
                return
            self.outgoing = self.outgoing[sent:]

    def write(self, command):
        if self.socket is None or self.disabled:
            return False
        self.outgoing += command.encode() + b"\n"
        self.flush()
        return not self.outgoing and not self.eof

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

    def read(self):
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
                self.events.append(message["event"])
                self.event_records.append((self.sequence, message["event"]))
                events.append(message["event"])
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


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--cpus", type=int, choices=(1, 4), required=True)
    parser.add_argument("--mmu", choices=("on", "off"), default="on")
    parser.add_argument("--diagnostics", help="Capture handoff checkpoints if the EFI application returns")
    parser.add_argument("--kernel-elf", help="Matching ELF for the optional checkpoint capture")
    parser.add_argument("--execution", choices=("el0", "el1"), default="el0")
    parser.add_argument("--target-level", type=int, choices=(1, 2), default=1)
    parser.add_argument("--gdb-socket")
    parser.add_argument("--qmp-socket")
    parser.add_argument("--retained-image", help="Retained service image for the relocated terminal loop")
    parser.add_argument("--el2-context", action="store_true")
    parser.add_argument("--hvc-boot-exit", action="store_true")
    parser.add_argument("--runtime-fault", action="store_true",
                        help="run the post-EBS retained-vector fault fixture")
    parser.add_argument("--runtime-reset", action="store_true",
                        help="require the production Runtime fault conduit to reboot")
    parser.add_argument("--fault-timeout", type=float,
                        help="override the per-accelerator post-EBS fault deadline")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.el2_context and (args.execution != "el0" or args.target_level != 2):
        parser.error("--el2-context requires software execution and physical EL2 handoff")
    if args.hvc_boot_exit and (args.execution != "el0" or args.target_level != 2):
        parser.error("--hvc-boot-exit requires software execution and physical EL2 handoff")
    if args.runtime_fault and (args.execution != "el0" or args.target_level != 1):
        parser.error("--runtime-fault requires a physical EL1 handoff")
    if args.runtime_reset and not args.runtime_fault:
        parser.error("--runtime-reset requires --runtime-fault")
    stem = "RuntimeFault" if args.runtime_fault else ("MmuHvcHandoff" if args.hvc_boot_exit else "MmuHandoff")
    runtime_pages = 8192
    fixture = stem + ("Off" if args.mmu == "off" else "") + ".efi"
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    qmp_path = args.qmp_socket or qmp_path_from_command(command)
    if args.runtime_reset and not qmp_path:
        parser.error("--runtime-reset requires a QMP socket")
    paused_command = "-S" in command
    fault_timeout = args.fault_timeout if args.fault_timeout is not None else accel_fault_timeout(command)
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    handlers = {}
    objects = {}
    serial = SerialStream()
    qmp = QmpMonitor(qmp_path, cont_after_capabilities=args.runtime_reset and paused_command) if qmp_path else None
    inotify = None
    observer = None
    gdb_proc = None
    gdb_output = bytearray()
    gdb_wfe = None
    pidfd = None
    phase = "login"
    deadline = time.monotonic() + 90.0
    runtime_id = None
    handoff_line = 0
    handoff_start = 0
    runtime_range = None
    runtime_range_line = None
    runtime_checkpoint = None
    runtime_checkpoint_line = None
    reset_start_seq = None
    reset_checkpoint_pending = False
    reset_checkpoint_stop_id = None
    reset_boot_seen = False
    reset_boundary_id = None
    reset_boundary_pending = False
    park_verified = False
    reset_verified = False
    drain_timed_out = False
    forced_shutdown = False
    qmp_registered = False
    qmp_disconnected = False
    shutdown_started = False
    stdout_closed = False
    fatal_seen = False
    process_exited = False
    checkpoint_pattern = re.compile(
        rb"EFI Runtime: retained (?:EL1|EL2) vectors=(0x[0-9a-fA-F]+) state=(0x[0-9a-fA-F]+)"
    )
    # The continuation kernel does not always reinitialize a boot serial
    # backend, but its architecture entry is always logged after a reset.
    boot_pattern = re.compile(rb"Booting kernel on CPU")

    def register(fileobj, kind):
        selector.register(fileobj, selectors.EVENT_READ)
        if isinstance(fileobj, int):
            fd = fileobj
        else:
            try:
                fd = fileobj.fileno()
            except (AttributeError, OSError, ValueError):
                fd = 1 if kind == "stdout" else 0
        handlers[fd] = kind
        objects[fd] = fileobj

    def unregister(fd):
        fileobj = objects.pop(fd, None)
        handlers.pop(fd, None)
        if fileobj is not None:
            try:
                selector.unregister(fileobj)
            except (KeyError, ValueError):
                pass

    def close_inotify():
        nonlocal inotify
        if inotify is not None:
            unregister(inotify.fd)
            inotify.close()
            inotify = None

    def drain_stdout(log):
        nonlocal stdout_closed, process_exited
        if stdout_closed:
            return
        while select.select([process.stdout], [], [], 0)[0]:
            data = os.read(process.stdout.fileno(), 65536)
            if not data:
                stdout_closed = True
                unregister(process.stdout.fileno())
                if pidfd is None and process.poll() is not None:
                    process_exited = True
                return
            serial.append(data)
            log.write(data)

    register(process.stdout, "stdout")
    try:
        pid = getattr(process, "pid", None)
        if isinstance(pid, int) and hasattr(os, "pidfd_open"):
            try:
                pidfd = os.pidfd_open(pid)
                register(pidfd, "pidfd")
            except (OSError, ProcessLookupError):
                pidfd = None
        if qmp is not None and qmp.connect():
            register(qmp.socket, "qmp")
            qmp_registered = True
        elif qmp is not None:
            exists = qmp.path.exists()
            watch_path = qmp.path if exists else qmp.path.parent
            watch_mask = (IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF) if exists else (IN_CREATE | IN_MOVED_TO)
            try:
                inotify = Inotify(watch_path, watch_mask)
            except OSError:
                inotify = None
            if inotify is not None:
                register(inotify.fd, "inotify")
                if qmp.connect():
                    register(qmp.socket, "qmp")
                    qmp_registered = True
                    close_inotify()
    except BaseException:
        if inotify is not None:
            inotify.close()
        selector.close()
        raise

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

    def start_shutdown():
        nonlocal phase, shutdown_started, deadline, forced_shutdown
        if shutdown_started:
            return
        shutdown_started = True
        phase = "drain"
        deadline = time.monotonic() + 10.0
        if qmp is None or not qmp.write('{"execute":"quit"}'):
            forced_shutdown = True
            if process.poll() is None:
                try:
                    process.terminate()
                except ProcessLookupError:
                    pass

    def start_park_debugger(state, vectors):
        nonlocal gdb_proc, gdb_wfe, deadline
        if args.retained_image:
            image = Path(args.retained_image).read_bytes()
        else:
            if not args.kernel_elf:
                raise RuntimeError("missing kernel ELF for the retained terminal loop")
            image = retained_blob_from_elf(args.kernel_elf)
        offset = retained_park_offset(image)
        gdb_wfe = vectors + offset
        commands = [
            "set pagination off", "set confirm off",
            f"target remote {args.gdb_socket}",
            f"break *{gdb_wfe:#x}",
            "continue",
            f"monitor xp /1gx {state:#x}",
            f"monitor xp /1gx {state + 8:#x}",
            f"monitor xp /1gx {state + 32:#x}",
            f"monitor xp /1gx {state + 40:#x}",
            f"monitor xp /1gx {state + 48:#x}",
            f"monitor xp /1gx {state + 104:#x}",
            "info registers pc",
            "x/1wx $pc",
            "detach",
        ]
        gdb_proc = subprocess.Popen(
            ["gdb", "-batch", "-nx", "-q", args.kernel_elf] +
            sum((["-ex", command_text] for command_text in commands), []),
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        register(gdb_proc.stdout, "gdb")
        deadline = time.monotonic() + fault_timeout

    def fail_on_fatal():
        """Raise once the guest finished its report; True while the rest is still coming."""
        nonlocal deadline, fatal_seen
        fatal = serial.fatal()
        if fatal is None:
            return False
        if not fatal_seen:
            fatal_seen = True
            deadline = min(deadline, time.monotonic() + 5.0)
        if stdout_closed or serial.fatal_complete() or time.monotonic() >= deadline:
            raise RuntimeError(f"EFI MMU physical continuation failed: {fatal}")
        return True

    def process_serial_state():
        nonlocal observer, phase, deadline
        nonlocal runtime_id, handoff_start, handoff_line, runtime_range, runtime_range_line
        nonlocal runtime_checkpoint, runtime_checkpoint_line, reset_start_seq
        nonlocal reset_checkpoint_pending, reset_checkpoint_stop_id
        nonlocal reset_boot_seen, park_verified
        nonlocal reset_boundary_id, reset_boundary_pending, reset_verified, gdb_proc
        if observer is not None:
            observer.check_early_return()
        if fail_on_fatal():
            return
        if phase == "login" and re.search(rb"login: ?$", bytes(serial.data)):
            send("root\n")
            phase = "shell"
        if phase == "shell" and re.search(rb"(?:^|\n)[^\r\n]*[#$] ?$", bytes(serial.data)):
            send(f"efi create --pages {runtime_pages} --execution {args.execution}\n")
            phase = "runtime"
        if phase == "runtime":
            refused = serial.find_line(re.compile(rb"efi: create: [^\r\n]+"))
            if refused:
                raise RuntimeError(refused[1][0].decode(errors="replace"))
            pattern = re.compile(
                rb"(\d+) generation=\d+ execution=" + args.execution.encode() +
                rb" state=live pages=" + str(runtime_pages).encode() + rb" "
            )
            found = serial.find_line(pattern)
            if found:
                runtime_id = found[1][1].decode()
                if args.el2_context:
                    send(f"efi run --runtime {runtime_id} /efi/El2Context.efi\n")
                    phase = "context"
                else:
                    handoff_start = len(serial.data)
                    handoff_line = len(serial.lines)
                    send(f"efi run --runtime {runtime_id} /efi/{fixture} {args.cpus}\n")
                    phase = "handoff"
        if phase == "context":
            completed = context_result(bytes(serial.data), runtime_id)
            if completed is not None:
                if not completed:
                    raise RuntimeError("logical EL2 context probe did not complete successfully")
                handoff_start = len(serial.data)
                handoff_line = len(serial.lines)
                send(f"efi run --runtime {runtime_id} /efi/{fixture} {args.cpus}\n")
                phase = "handoff"
        if args.runtime_fault and phase in ("handoff", "drain"):
            range_pattern = re.compile(
                rb"EFI_RUNTIME_VECTOR_FAULT_RANGE: start=([0-9a-fA-F]+) end=([0-9a-fA-F]+)"
            )
            if runtime_range is None:
                found = serial.find_line(range_pattern, handoff_line)
                if found:
                    runtime_range_line = found[0]
                    runtime_range = (int(found[1][1], 16), int(found[1][2], 16))
            if runtime_range is not None and runtime_checkpoint is None:
                found = serial.find_line(checkpoint_pattern, runtime_range_line + 1)
                if found:
                    runtime_checkpoint_line = found[0]
                    runtime_checkpoint = (int(found[1][1], 16), int(found[1][2], 16))
                    vectors, state = runtime_checkpoint
                    if args.runtime_reset:
                        phase = "reset"
                        deadline = time.monotonic() + fault_timeout
                        reset_checkpoint_pending = True
                        reset_checkpoint_stop_id = qmp.command("stop") if qmp is not None else None
                        if reset_checkpoint_stop_id is None:
                            raise RuntimeError("QMP monitor disconnected before the PSCI reset")
                    else:
                        phase = "park"
                        if not args.gdb_socket or not args.kernel_elf:
                            raise RuntimeError("missing production retained-vector checkpoint debugger")
                        start_park_debugger(state, vectors)
        if args.runtime_fault and phase == "reset":
            if serial.find_line(checkpoint_pattern, runtime_checkpoint_line + 1):
                raise RuntimeError("second reset attempt before the first reboot verdict")
            if (reset_checkpoint_pending and qmp is not None
                    and reset_checkpoint_stop_id in qmp.responses):
                reset_start_seq = qmp.responses[reset_checkpoint_stop_id]
                reset_checkpoint_pending = False
                reset_checkpoint_stop_id = None
                if qmp.command("cont") is None:
                    raise RuntimeError("QMP monitor disconnected before checkpoint resume")
            if not reset_boot_seen:
                boot = serial.find_line(boot_pattern, runtime_checkpoint_line + 1)
                if boot:
                    reset_boot_seen = True
            if (reset_boot_seen and not reset_checkpoint_pending
                    and not reset_boundary_pending and not reset_verified):
                if qmp is None or reset_start_seq is None:
                    raise RuntimeError("missing QMP monitor for first reboot verdict")
                boundary = qmp.command("query-status")
                if boundary is None:
                    raise RuntimeError("QMP monitor disconnected before the first reboot verdict")
                reset_boundary_id = boundary
                reset_boundary_pending = True
            if reset_boundary_pending and qmp is not None and reset_boundary_id in qmp.responses:
                boundary_seq = qmp.responses[reset_boundary_id]
                valid = any(
                    event == "RESET" and reset_start_seq < sequence < boundary_seq
                    for sequence, event in qmp.event_records
                )
                reset_boundary_pending = False
                reset_boundary_id = None
                if not valid:
                    raise RuntimeError(
                        "first reboot after checkpoint had no QMP RESET before the ordering boundary"
                    )
                reset_verified = True
                start_shutdown()
        if not args.runtime_fault and phase == "handoff":
            if re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=", bytes(serial.data[handoff_start:])):
                if observer is not None:
                    observer.close()
                    observer = None
                if args.diagnostics:
                    capture_handoff(args.diagnostics, args.kernel_elf)
                raise RuntimeError("EFI MMU application returned before physical continuation")

    park_failure = None
    try:
        if args.gdb_socket and not args.runtime_fault:
            if not args.kernel_elf:
                raise RuntimeError('physical-level verification requires the matching kernel ELF')
            observer = HandoffObserver(
                process, args.gdb_socket, args.kernel_elf, args.target_level,
                args.log + '.level.log', require_service_return=args.hvc_boot_exit,
            )
        with open(args.log, "wb", buffering=0) as log:
            while True:
                if phase == "drain" and stdout_closed:
                    if process_exited or pidfd is None:
                        break
                if not selector.get_map():
                    break
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    fail_on_fatal()
                    if phase == "drain":
                        drain_timed_out = True
                        forced_shutdown = True
                        if process.poll() is None:
                            process.kill()
                        process.wait(timeout=5)
                        while True:
                            data = os.read(process.stdout.fileno(), 65536)
                            if not data:
                                break
                            serial.append(data)
                            log.write(data)
                        break
                    raise RuntimeError(f"EFI MMU handoff deadline expired during {phase}")
                events = selector.select(timeout=remaining)
                if not events:
                    continue
                qmp_keys = []
                for key, _mask in events:
                    kind = handlers.get(key.fd)
                    if kind == "qmp":
                        qmp_keys.append(key)
                        continue
                    if kind == "stdout":
                        data = os.read(key.fd, 65536)
                        if data:
                            serial.append(data)
                            log.write(data)
                        else:
                            stdout_closed = True
                            unregister(key.fd)
                            if pidfd is None and process.poll() is not None:
                                process_exited = True
                    elif kind == "gdb":
                        data = os.read(key.fd, 65536)
                        if data:
                            gdb_output.extend(data)
                        else:
                            unregister(key.fd)
                            gdb_proc.wait(timeout=5)
                            if gdb_proc.returncode != 0:
                                park_failure = (
                                    "terminal loop debugger failed: " +
                                    gdb_output.decode(errors="replace")[-500:]
                                )
                            else:
                                text = gdb_output.decode(errors="replace")
                                magic = gdb_word(text, runtime_checkpoint[1])
                                count = gdb_word(text, runtime_checkpoint[1] + 8)
                                esr = gdb_word(text, runtime_checkpoint[1] + 32)
                                elr = gdb_word(text, runtime_checkpoint[1] + 40)
                                far = gdb_word(text, runtime_checkpoint[1] + 48)
                                vbar = gdb_word(text, runtime_checkpoint[1] + 104)
                                pc_match = re.search(r"^pc\s+0x([0-9a-fA-F]+)", text, re.MULTILINE)
                                word_match = re.search(
                                    r"^0x[0-9a-fA-F]+:\s+0x([0-9a-fA-F]+)", text, re.MULTILINE
                                )
                                pc = int(pc_match[1], 16) if pc_match else None
                                word = int(word_match[1], 16) if word_match else None
                                if magic != FAULT_MAGIC or count != 1:
                                    park_failure = (
                                        "post-EBS fault was not recorded at terminal loop "
                                        f"(magic={magic!r} count={count!r})"
                                    )
                                elif vbar != runtime_checkpoint[0]:
                                    park_failure = (
                                        "post-EBS fault VBAR does not match the installed retained vectors"
                                    )
                                elif not is_park_loop(pc, word, gdb_wfe):
                                    park_failure = (
                                        "debugger did not stop at the relocated terminal loop "
                                        f"(pc={pc!r} word={word!r} wfe={gdb_wfe:#x})"
                                    )
                                elif esr is None or elr is None or far is None:
                                    park_failure = "post-EBS fault record lacks ESR/FAR/ELR"
                                elif far != 0xbeefdeadbeefdead or (esr >> 26) & 0x3f != 0x25 or not (
                                        runtime_range[0] <= elr < runtime_range[1]):
                                    park_failure = (
                                        f"unexpected post-EBS fault (esr={esr:#x} far={far:#x} "
                                        f"elr={elr:#x} range={runtime_range[0]:#x}-{runtime_range[1]:#x})"
                                    )
                                else:
                                    park_verified = True
                            gdb_proc = None
                            if park_failure is None:
                                start_shutdown()
                            else:
                                raise RuntimeError(park_failure)
                    elif kind == "inotify":
                        inotify.drain()
                        if qmp is not None and not qmp_registered:
                            if qmp.connect():
                                register(qmp.socket, "qmp")
                                qmp_registered = True
                                close_inotify()
                    elif kind == "pidfd":
                        process_exited = True
                        process.poll()
                        unregister(key.fd)
                        os.close(pidfd)
                        pidfd = None
                process_serial_state()
                for key in qmp_keys:
                    qmp.read()
                    if qmp.eof:
                        unregister(key.fd)
                        qmp.close()
                        qmp_registered = False
                        qmp_disconnected = True
                if qmp_keys:
                    drain_stdout(log)
                    process_serial_state()
                if qmp_disconnected and args.runtime_reset and not reset_verified:
                    raise RuntimeError("QMP monitor disconnected before the PSCI reset")
                if qmp is not None and not qmp_registered and not qmp.disabled:
                    if qmp.connect():
                        register(qmp.socket, "qmp")
                        qmp_registered = True
                        close_inotify()
                        process_serial_state()
            if drain_timed_out:
                raise RuntimeError("EFI MMU handoff serial drain timed out after forced shutdown")
            if forced_shutdown:
                raise RuntimeError("EFI MMU handoff used forced shutdown; verdict rejected")
            if args.runtime_fault:
                if gdb_proc is not None:
                    raise RuntimeError("terminal loop debugger did not finish")
                if process.poll() is None:
                    raise RuntimeError("guest process did not exit before the handoff verdict")
                if not runtime_range or runtime_checkpoint is None:
                    raise RuntimeError("missing production retained-vector checkpoint")
                marker_pattern = re.compile(
                    rb"EFI Runtime [0-9]+ handoff: runtime services activated, ExitBootServices took [0-9]+ms"
                )
                marker = serial.find_line(marker_pattern, runtime_checkpoint_line + 1)
                if marker is None:
                    raise RuntimeError("missing post-vector handoff activation marker")
                fail_on_fatal()
                if args.runtime_reset:
                    if not reset_verified:
                        raise RuntimeError("production PSCI conduit did not reset the guest")
                    print("PASS: production EBS retained-vector reset path rebooted the guest")
                    return
                entry_pattern = re.compile(
                    rb"kexec-arm64: entering EL[12] at 0x[0-9a-fA-F]+"
                )
                entry = serial.find_line(entry_pattern, marker[0] + 1)
                if entry is None:
                    raise RuntimeError("missing complete final kexec entry line after runtime activation")
                if serial.partial:
                    partial = bytes(serial.partial).decode(errors="replace")
                    raise RuntimeError(f"truncated post-EBS park serial output: {partial}")
                if not park_verified:
                    raise RuntimeError("post-EBS fault was not verified at the terminal loop")
                print("PASS: production EBS switch installed retained vectors and recorded a post-EBS fault")
                return
            prefix = f"EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL{args.target_level} saved TTBR0 and retained RS".encode()
            if prefix not in serial.data:
                raise RuntimeError("missing actual MMU-on firmware continuation marker")
            if b"EFI_ARM64_PENDING_MMU_PASS: pre-EBS register readback" not in serial.data:
                raise RuntimeError("missing simulated pending register verification")
            if args.el2_context and b"EFI_EL2_BANKS_PASS:" not in serial.data:
                raise RuntimeError("missing repeated EL2/EL1 context switching proof")
            if args.hvc_boot_exit and b"EFI_ARM64_HVC_HANDOFF_PASS:" not in serial.data:
                raise RuntimeError("missing native HVC handler return after actual EBS")
            marker = f"EFI_ARM64_PENDING_MMU_{args.mmu.upper()}_PASS: real EL{args.target_level} registers match pending state".encode()
            if marker not in serial.data:
                raise RuntimeError(f"missing real EL{args.target_level} pending-MMU restoration verification")
            if args.target_level == 2 and b'EFI_ARM64_EL1_BANK_PASS: post-EBS EL2 to EL1 MSR and ERET' not in serial.data:
                raise RuntimeError('missing real post-EBS EL2 to EL1 register-bank and runtime-service verification')
            if args.target_level == 2 and b'EFI_ARM64_RUNTIME_CLOCK_OFFSET_PASS:' not in serial.data:
                raise RuntimeError('missing retained RTC verification after native CNTVOFF changes')
            warning = b"MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff"
            if args.execution == 'el1':
                warning = b"guest MMU configuration remains isolated until physical handoff"
            if bytes(serial.data).count(warning) != 1:
                raise RuntimeError("pre-EBS MMU warning must appear exactly once despite repeated register writes")
            if f"EFI_ARM64_CPUS_OFF_PASS: {args.cpus-1}".encode() not in serial.data:
                raise RuntimeError("missing actual post-handoff PSCI CPU-off verification")
            if process.returncode != 0:
                raise RuntimeError(f"QEMU returned {process.returncode}")
            if observer is not None:
                observer.check()
            print("PASS: actual EFI EBS restored firmware TTBR0 and exercised retained RS with MMU enabled")
    except BaseException:
        if observer is not None:
            observer.close()
        if gdb_proc is not None and gdb_proc.poll() is None:
            gdb_proc.kill()
            gdb_proc.wait(timeout=5)
        capture_failure(process, args.gdb_socket, args.kernel_elf, args.log + '.failure.gdb.log')
        raise
    finally:
        if observer is not None:
            observer.close()
        if gdb_proc is not None and gdb_proc.poll() is None:
            gdb_proc.kill()
            gdb_proc.wait(timeout=5)
        close_inotify()
        if qmp is not None:
            qmp.close()
        if pidfd is not None:
            try:
                selector.unregister(pidfd)
            except (KeyError, ValueError):
                pass
            os.close(pidfd)
        selector.close()
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        process.stdin.close()
        process.stdout.close()


if __name__ == "__main__":
    def cancelled(signum, _frame):
        raise SystemExit(f'EFI MMU handoff cancelled by signal {signum}')

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        run()
    except (OSError, RuntimeError) as error:
        raise SystemExit(f"FAIL: {error}")
