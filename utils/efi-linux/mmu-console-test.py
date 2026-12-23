# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject partial or unsuccessful context results before attempting EBS."""
import importlib.util
import contextlib
import io
import os
import signal
import struct
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import types
import unittest
from unittest.mock import patch


CONSOLE = Path(os.environ.get('MMU_CONSOLE', Path(__file__).with_name('mmu-console.py')))
spec = importlib.util.spec_from_file_location('mmu_console', CONSOLE)
console = importlib.util.module_from_spec(spec)
spec.loader.exec_module(console)


class ContextResultTest(unittest.TestCase):
    markers = b'EFI_EL2_BANKS_PASS:\nEFI_HVC_BOOT_EXIT_CONTEXT_PASS:\n'
    result = b'Runtime 2 generation 1: EFI_STATUS=0x0000000000000000 valid=1 exit=0\r\n'

    def test_memory_words_are_read_with_and_without_address_padding(self):
        for line in ("0000000056000008: 0x0000000000000001", "56000008: 0x0000000000000001"):
            self.assertEqual(console.gdb_word(line + "\r\n", 0x56000008), 1)
            self.assertIsNone(console.gdb_word(line + "\r\n", 0x6000008))

    def test_partial_status_or_exit_fields_never_start_the_handoff(self):
        for size in range(len(self.result)):
            with self.subTest(size=size):
                self.assertIsNone(console.context_result(self.markers + self.result[:size], '2'))
        self.assertTrue(console.context_result(self.markers + self.result, '2'))

    def test_markers_cannot_hide_a_fault_or_a_reported_error(self):
        for result in (
            self.result.replace(b'valid=1', b'valid=0'),
            self.result.replace(b'exit=0', b'exit=139'),
            self.result.replace(b'exit=0', b'exit=-9'),
            self.result.replace(b'0x0000000000000000', b'0x8000000000000003'),
        ):
            with self.subTest(result=result):
                self.assertFalse(console.context_result(self.markers + result, '2'))

    def test_another_runtime_or_missing_proof_is_not_accepted(self):
        self.assertIsNone(console.context_result(self.markers + self.result, '3'))
        self.assertFalse(console.context_result(self.result, '2'))
        self.assertFalse(console.context_result(b'EFI_EL2_BANKS_PASS:\n' + self.result, '2'))


def make_fake_elf(path):
    blob = bytearray(0x2000)
    struct.pack_into('<II', blob, 0x1488, 0xd503205f, 0x17ffffff)
    strings = b'\0efi_retained_blob_start\0efi_retained_blob_end\0'
    start_name = strings.index(b'efi_retained_blob_start')
    end_name = strings.index(b'efi_retained_blob_end')
    symbols = b''.join([
        b'\0' * 24,
        struct.pack('<IBBHQQ', start_name, 0, 0, 1, 0x400000, len(blob)),
        struct.pack('<IBBHQQ', end_name, 0, 0, 1, 0x400000 + len(blob), 0),
    ])
    blob_offset = 0x1000
    symbol_offset = (blob_offset + len(blob) + 7) & ~7
    string_offset = symbol_offset + len(symbols)
    section_offset = (string_offset + len(strings) + 7) & ~7
    section_size = 64
    data = bytearray(section_offset + 3 * section_size)
    data[0:16] = b'\x7fELF\x02\x01\x01' + b'\0' * 9
    struct.pack_into('<HHIQQQIHHHHHH', data, 16, 2, 183, 1, 0x400000,
                     64, section_offset, 0, 64, 56, 1, section_size, 3, 0)
    struct.pack_into('<IIQQQQQQ', data, 64, 1, 5, blob_offset, 0x400000,
                     0x400000, len(blob), len(blob) + 0x1000, 0x1000)
    data[blob_offset:blob_offset + len(blob)] = blob
    data[symbol_offset:symbol_offset + len(symbols)] = symbols
    data[string_offset:string_offset + len(strings)] = strings
    struct.pack_into('<IIQQQQIIQQ', data, section_offset + section_size,
                     0, 2, 0, 0, symbol_offset, len(symbols), 2, 0, 8, 24)
    struct.pack_into('<IIQQQQIIQQ', data, section_offset + 2 * section_size,
                     0, 3, 0, 0, string_offset, len(strings), 0, 0, 1, 0)
    Path(path).write_bytes(data)


FAKE_QEMU = r'''
import json
import os
import signal
import socket
import sys
import threading

args = sys.argv[1:]
scenario = "park"
qmp_path = None
paused = "-S" in args
index = 0
while index < len(args):
    if args[index] == "--scenario" and index + 1 < len(args):
        scenario = args[index + 1]
        index += 2
        continue
    if args[index] == "-qmp" and index + 1 < len(args):
        value = args[index + 1]
        if value.startswith("unix:"):
            qmp_path = value[5:].split(",", 1)[0]
        index += 2
        continue
    index += 1

lock = threading.Lock()
def emit(text):
    with lock:
        os.write(1, text.encode())

guest_start = threading.Event()
capabilities_seen = threading.Event()
stopped = threading.Event()
resume_after_stop = threading.Event()
qmp_conn = None

def send_qmp(message):
    with lock:
        conn = qmp_conn
        if conn is None:
            return
        try:
            conn.sendall((json.dumps(message) + "\n").encode())
        except OSError:
            pass

def close_qmp():
    global qmp_conn
    with lock:
        conn = qmp_conn
        qmp_conn = None
    if conn is not None:
        try:
            conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            conn.close()
        except OSError:
            pass

def emit_activation():
    emit("[ 2.000] INFO: EFI Runtime 2 handoff: runtime services activated, ExitBootServices took 4ms\r\n")
    emit("[ 2.100] INFO: kexec-arm64: entering EL1 at 0x4c0011a8\r\n")
    emit("[ 9.000] WARN: test shutdown tail warning\r\n")

bound = threading.Event()
def qmp_server():
    global qmp_conn
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        os.unlink(qmp_path)
    except FileNotFoundError:
        pass
    server.bind(qmp_path)
    server.listen(1)
    bound.set()
    conn, _ = server.accept()
    with lock:
        qmp_conn = conn
    try:
        conn.sendall(b'{"QMP":{"version":{}}}\n')
    except OSError:
        return
    buffer = b""
    while True:
        try:
            data = conn.recv(4096)
        except OSError:
            return
        if not data:
            return
        buffer += data
        while b"\n" in buffer:
            line, buffer = buffer.split(b"\n", 1)
            try:
                message = json.loads(line)
            except Exception:
                continue
            command = message.get("execute")
            if command == "qmp_capabilities":
                try:
                    conn.sendall(b'{"return":{}}\n')
                except OSError:
                    return
                if scenario == "reset-early":
                    send_qmp({"event": "RESET", "data": {}})
                capabilities_seen.set()
            elif command == "cont":
                reply = {"return": {}}
                if "id" in message:
                    reply["id"] = message["id"]
                with lock:
                    try:
                        conn.sendall((json.dumps(reply) + "\n").encode())
                    except OSError:
                        return
                if stopped.is_set():
                    stopped.clear()
                    resume_after_stop.set()
                else:
                    guest_start.set()
            elif command == "stop":
                stopped.set()
                reply = {"return": {}}
                if "id" in message:
                    reply["id"] = message["id"]
                with lock:
                    try:
                        conn.sendall((json.dumps(reply) + "\n").encode())
                    except OSError:
                        return
            elif command == "query-status":
                reply = {"return": {
                    "status": "running", "singlestep": False, "running": True,
                }}
                if "id" in message:
                    reply["id"] = message["id"]
                with lock:
                    try:
                        conn.sendall((json.dumps(reply) + "\n").encode())
                    except OSError:
                        return
            elif command == "quit":
                if scenario == "park-drain-timeout":
                    emit_activation()
                    threading.Event().wait(30)
                    return
                if scenario == "park-partial-entry":
                    emit("[ 2.000] INFO: EFI Runtime 2 handoff: runtime services activated, ExitBootServices took 4ms\r\n")
                    emit("[ 9.000] WARN: test shutdown tail warning\r\n")
                    emit("[ 2.100] INFO: kexec-arm64: entering EL1 at 0x4c0011a8")
                    os._exit(0)
                emit_activation()
                if scenario == "park-partial-panic":
                    emit("PANIC: late failure")
                elif scenario == "park-partial-residual":
                    emit("residual tail without newline")
                os._exit(0)

def sync_wait_ready():
    sync_dir = os.environ.get("FAKE_SYNC_DIR")
    if not sync_dir:
        return
    fd = os.open(os.path.join(sync_dir, "ready"), os.O_WRONLY)
    os.write(fd, b"1")
    os.close(fd)
    fd = os.open(os.path.join(sync_dir, "go"), os.O_RDONLY)
    os.read(fd, 1)
    os.close(fd)

def sync_done():
    sync_dir = os.environ.get("FAKE_SYNC_DIR")
    if not sync_dir:
        return
    fd = os.open(os.path.join(sync_dir, "done"), os.O_WRONLY)
    os.write(fd, b"1")
    os.close(fd)

def guest():
    if paused:
        if not guest_start.wait(4):
            os._exit(2)
    elif scenario in ("reset", "reset-no-event", "reset-early", "reset-stale-boot",
                      "reset-loop", "reset-missing-first-second", "reset-stale-pre",
                      "qmp-disconnect"):
        capabilities_seen.wait(2)
    emit("kernel login: ")
    sys.stdin.readline()
    emit("\n# ")
    sys.stdin.readline()
    if scenario == "create-refused":
        emit("\nefi: create: Cannot allocate memory\n# ")
        threading.Event().wait(30)
        return
    emit("\n2 generation=1 execution=el0 state=live pages=8192 free=8192\n")
    sys.stdin.readline()
    emit("EFI_RUNTIME_VECTOR_FAULT_RANGE: start=000000004e000100 end=000000004e000110\r\n")
    if scenario == "live-panic":
        emit("[ 9.000] EMERG: PANIC: worker wait ")
        threading.Event().wait(0.3)
        emit("expired: last state=parked\r\n")
        threading.Event().wait(0.3)
        emit("[ 9.001] EMERG:   #0 worker_stop+0x40\r\n[ 9.002] EMERG: reboot in 10 seconds...\r\n")
        threading.Event().wait(30)
        return
    boot = "[ 3.000] INFO: Booting kernel on CPU 0x0000000000\r\n"
    if scenario.startswith("reset"):
        emit(boot)
    if scenario == "reset-stale-boot":
        emit(boot)
        emit(boot)
    if scenario == "reset-stale-pre":
        sync_wait_ready()
        send_qmp({"event": "RESET", "data": {}})
        emit("[ 1.000] INFO: EFI Runtime: retained EL1 vectors=0x4de11800")
        emit(" state=0x4e000000\r\n")
        emit("[ 2.000] INFO: EFI Runtime 2 handoff: runtime services activated, ExitBootServices took 4ms\r\n")
        emit(boot)
        sync_done()
        threading.Event().wait(30)
        return
    emit("[ 1.000] INFO: EFI Runtime: retained EL1 vectors=0x4de11800")
    emit(" state=0x4e000000\r\n")
    if scenario in ("reset", "reset-immediate"):
        resume_after_stop.wait(10)
        send_qmp({"event": "RESET", "data": {}})
        emit(boot)
    elif scenario == "reset-no-event":
        resume_after_stop.wait(10)
        emit(boot)
        emit(boot)
    elif scenario == "reset-early":
        resume_after_stop.wait(10)
        emit(boot)
        emit(boot)
    elif scenario == "reset-stale-boot":
        resume_after_stop.wait(10)
        send_qmp({"event": "RESET", "data": {}})
    elif scenario == "reset-loop":
        resume_after_stop.wait(10)
        for _ in range(3):
            send_qmp({"event": "RESET", "data": {}})
            emit(boot)
    elif scenario == "reset-missing-first-second":
        resume_after_stop.wait(10)
        emit(boot)
        emit("[ 1.000] INFO: EFI Runtime: retained EL1 vectors=0x4de11800")
        emit(" state=0x4e000000\r\n")
        send_qmp({"event": "RESET", "data": {}})
    elif scenario == "park-qmp-disconnect":
        emit("[ 2.000] INFO: EFI Runtime 2 handoff: runtime services activated, ExitBootServices took 4ms\r\n")
        emit("[ 2.100] INFO: kexec-arm64: entering EL1 at 0x4c0011a8\r\n")
        close_qmp()
    elif scenario == "qmp-disconnect":
        close_qmp()
    threading.Event().wait(30)

if qmp_path:
    threading.Thread(target=qmp_server, daemon=True).start()
    bound.wait(2)
def on_sigterm(_signum, _frame):
    os.write(1, b"[ 9.000] WARN: test shutdown tail warning\r\n")
    os._exit(0)
signal.signal(signal.SIGTERM, on_sigterm)
threading.Thread(target=guest, daemon=True).start()
threading.Event().wait(30)
'''


FAKE_GDB = r'''
import os
import re
import sys
import time

args = sys.argv[1:]
joined = " ".join(args)
armed = "continue" in joined and "break" in joined
if os.environ.get("FAKE_GDB_REQUIRE_BREAK") == "1" and not armed:
    print("000000004e000000: 0x0000000000000000")
    print("000000004e000008: 0x0000000000000000")
    print("pc             0x000000004de11488")
    print("0x4de11488:\t0xd503205f")
    sys.exit(0)
delay = float(os.environ.get("FAKE_GDB_DELAY", "0"))
if delay:
    time.sleep(delay)
state = 0x4e000000
for index, arg in enumerate(args):
    match = re.search(r"monitor xp /1gx (0x[0-9a-fA-F]+)", arg)
    if match:
        state = int(match.group(1), 16)
        break
values = {
    0: 0x544c465452585541,
    8: 1,
    32: (0x25 << 26) | 4,
    40: 0x4e000108,
    48: 0xbeefdeadbeefdead,
    104: 0x4de11800,
}
for offset, value in values.items():
    print(f"{state + offset:016x}: 0x{value:016x}")
print("pc             0x000000004de11488")
print("0x4de11488:\t0xd503205f")
'''


class RuntimeFaultHarnessTest(unittest.TestCase):
    def run_console(self, scenario, reset=False, timeout=2.0, env=None,
                    paused=False, process_timeout=30, delayed_observer=False):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='efi-mmu-event-', dir=output) as temporary:
            directory = Path(temporary)
            bin_dir = directory / 'bin'
            bin_dir.mkdir()
            elf = directory / 'kernel.elf'
            make_fake_elf(elf)
            qemu = directory / 'fake-qemu.py'
            qemu.write_text(FAKE_QEMU)
            gdb = bin_dir / 'gdb'
            gdb.write_text('#!/usr/bin/env python3\n' + FAKE_GDB)
            gdb.chmod(0o755)
            log = directory / 'serial.log'
            socket_path = directory / 'gdb.sock'
            qmp_path = directory / 'qmp.sock'
            arguments = [
                sys.executable, str(CONSOLE),
                '--log', str(log), '--cpus', '1', '--runtime-fault',
                '--kernel-elf', str(elf), '--gdb-socket', str(socket_path),
                '--fault-timeout', str(timeout),
            ]
            if reset:
                arguments.append('--runtime-reset')
            arguments += [
                '--', sys.executable, str(qemu), '--scenario', scenario,
            ]
            if paused:
                arguments.append('-S')
            arguments += ['-qmp', f'unix:{qmp_path},server=on,wait=off']
            environment = os.environ.copy()
            environment['PATH'] = str(bin_dir) + os.pathsep + environment.get('PATH', '')
            if env:
                environment.update(env)
            if not delayed_observer:
                result = subprocess.run(
                    arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, timeout=process_timeout, env=environment,
                )
            else:
                sync_dir = directory / 'sync'
                sync_dir.mkdir()
                for name in ('ready', 'go', 'done'):
                    os.mkfifo(sync_dir / name)
                environment['FAKE_SYNC_DIR'] = str(sync_dir)
                process = subprocess.Popen(
                    arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, env=environment,
                )
                try:
                    fd = os.open(sync_dir / 'ready', os.O_RDONLY)
                    os.read(fd, 1)
                    os.close(fd)
                    os.kill(process.pid, signal.SIGSTOP)
                    os.waitpid(process.pid, os.WUNTRACED)
                    fd = os.open(sync_dir / 'go', os.O_WRONLY)
                    os.write(fd, b'1')
                    os.close(fd)
                    fd = os.open(sync_dir / 'done', os.O_RDONLY)
                    os.read(fd, 1)
                    os.close(fd)
                    os.kill(process.pid, signal.SIGCONT)
                    stdout, _stderr = process.communicate(timeout=process_timeout)
                except BaseException:
                    try:
                        os.kill(process.pid, signal.SIGCONT)
                    except OSError:
                        pass
                    process.kill()
                    raise
                result = subprocess.CompletedProcess(
                    arguments, process.returncode, stdout, ''
                )
            return result, log.read_text(errors='replace') if log.exists() else ''

    def test_refused_runtime_fails_without_waiting_for_the_deadline(self):
        result, _log = self.run_console('create-refused')
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('efi: create: Cannot allocate memory', result.stdout)

    def test_park_drains_post_vector_serial_through_shutdown(self):
        result, log = self.run_console('park', timeout=5.0)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('PASS: production EBS switch installed retained vectors', result.stdout)
        self.assertIn('EFI Runtime 2 handoff: runtime services activated', log)
        self.assertIn('test shutdown tail warning', log)

    def test_delayed_park_stop_waits_for_breakpoint_event(self):
        result, log = self.run_console('park', timeout=3.0, env={
            'FAKE_GDB_REQUIRE_BREAK': '1', 'FAKE_GDB_DELAY': '0.25',
        })
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('PASS: production EBS switch installed retained vectors', result.stdout)
        self.assertIn('test shutdown tail warning', log)

    def test_reset_requires_qmp_reset_event(self):
        result, _log = self.run_console('reset-no-event', reset=True, timeout=0.5)
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_reset_drains_post_reset_serial_through_shutdown(self):
        result, log = self.run_console('reset', reset=True, timeout=5.0)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('PASS: production EBS retained-vector reset path', result.stdout)
        self.assertIn('EFI Runtime 2 handoff: runtime services activated', log)
        self.assertIn('test shutdown tail warning', log)

    def test_park_rejects_partial_late_panic(self):
        result, log = self.run_console('park-partial-panic', timeout=5.0)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('PANIC: late failure', result.stdout)
        self.assertIn('PANIC: late failure', log)

    def test_live_panic_is_reported_in_full(self):
        result, log = self.run_console('live-panic', timeout=5.0)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('PANIC: worker wait expired: last state=parked', result.stdout)
        self.assertIn('worker_stop+0x40', log)
        self.assertIn('reboot in 10 seconds', log)

    def test_park_rejects_residual_partial_fragment(self):
        result, log = self.run_console('park-partial-residual', timeout=5.0)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('truncated post-EBS park serial output', result.stdout)
        self.assertIn('residual tail without newline', log)

    def test_park_requires_complete_final_entry_line(self):
        result, log = self.run_console('park-partial-entry', timeout=5.0)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('missing complete final kexec entry line', result.stdout)
        self.assertIn('entering EL1 at 0x4c0011a8', log)

    def test_park_drain_timeout_fails_after_forced_shutdown(self):
        result, log = self.run_console('park-drain-timeout', timeout=3.0, process_timeout=40)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('drain timed out after forced shutdown', result.stdout)
        self.assertIn('EFI Runtime 2 handoff: runtime services activated', log)

    def test_reset_early_event_without_handoff_reset_fails(self):
        result, _log = self.run_console('reset-early', reset=True, timeout=0.5)
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_reset_single_immediate_event_passes(self):
        try:
            result, log = self.run_console('reset-immediate', reset=True, timeout=5.0,
                                           paused=True, process_timeout=15)
        except subprocess.TimeoutExpired as error:
            self.fail(f'paused guest was not resumed: {error}')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('PASS: production EBS retained-vector reset path', result.stdout)
        self.assertIn('EFI Runtime 2 handoff: runtime services activated', log)

    def test_reset_requires_new_complete_boot_after_checkpoint(self):
        result, _log = self.run_console('reset-stale-boot', reset=True, timeout=0.5)
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_qmp_disconnect_fails_promptly_with_live_guest(self):
        start = time.monotonic()
        result, _log = self.run_console('qmp-disconnect', reset=True, timeout=6.0)
        elapsed = time.monotonic() - start
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('QMP monitor disconnected before the PSCI reset', result.stdout)
        self.assertLess(elapsed, 3.0)

    def test_reset_missing_first_real_second_fails(self):
        result, _log = self.run_console('reset-missing-first-second', reset=True, timeout=5.0)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('first reboot', result.stdout)

    def test_stale_reset_before_checkpoint_fails(self):
        result, _log = self.run_console('reset-stale-pre', reset=True, timeout=5.0,
                                        delayed_observer=True)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('first reboot', result.stdout)

    def test_park_fails_on_qmp_disconnect_forced_shutdown(self):
        result, log = self.run_console('park-qmp-disconnect', timeout=5.0, env={
            'FAKE_GDB_DELAY': '0.5',
        })
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('forced shutdown', result.stdout)
        self.assertIn('EFI Runtime 2 handoff: runtime services activated', log)
        self.assertIn('entering EL1 at 0x4c0011a8', log)
        self.assertIn('test shutdown tail warning', log)


class FailureOwnershipTest(unittest.TestCase):
    def exercise_return(self, level):
        output = Path(os.environ.get('O', 'build-agent2'))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='efi-mmu-owner-', dir=output) as temporary:
            directory = Path(temporary)
            events = []
            packets = [
                b'kernel login:', b'\n$ ',
                b'\n2 generation=1 execution=el0 state=live pages=8192 free=8192\n',
                b'\nRuntime 2 generation 1: EFI_STATUS=0x8000000000000006 valid=1 exit=1\n',
            ]

            class Input(io.BytesIO):
                def close(self):
                    self.sent = self.getvalue()
                    super().close()

            class Guest:
                stdin = Input()
                stdout = io.BytesIO()
                returncode = None

                def poll(self):
                    return self.returncode

                def terminate(self):
                    events.append('terminate')
                    self.returncode = -15

                def wait(self, **_options):
                    return self.returncode

            class Selector:
                def register(self, *_args):
                    pass

                def select(self, **_options):
                    return [(types.SimpleNamespace(fd=1), None)]

                def get_map(self):
                    return bool(packets)

                def close(self):
                    events.append('selector-close')

            class Observer:
                def __init__(self, *_args, **_options):
                    events.append('observer-start')

                def check_early_return(self):
                    pass

                def close(self):
                    events.append('observer-close')

            def capture(destination, elf):
                expected = ['observer-start', 'observer-close'] if level == 2 else []
                self.assertEqual(events, expected)
                self.assertEqual(destination, str(directory))
                self.assertEqual(elf, str(directory / 'matching-kernel.elf'))
                events.append('trace')

            arguments = [
                'mmu-console.py', '--log', str(directory / 'serial.log'), '--cpus', '1',
                '--diagnostics', str(directory), '--kernel-elf', str(directory / 'matching-kernel.elf'),
                '--target-level', str(level),
            ]
            if level == 2:
                arguments += ['--gdb-socket', str(directory / 'gdb.sock')]
            arguments += ['--', 'owned-qemu']
            guest = Guest()
            with contextlib.ExitStack() as stack:
                stack.enter_context(patch.object(sys, 'argv', arguments))
                start = stack.enter_context(patch.object(console.subprocess, 'Popen', return_value=guest))
                stack.enter_context(patch.object(console.selectors, 'DefaultSelector', Selector))
                stack.enter_context(patch.object(console.os, 'read', side_effect=lambda *_args: packets.pop(0)))
                stack.enter_context(patch.object(console, 'HandoffObserver', Observer))
                stack.enter_context(patch.object(console, 'capture_handoff', side_effect=capture))
                failure_capture = stack.enter_context(patch.object(console, 'capture_failure'))
                with self.assertRaisesRegex(RuntimeError, 'returned before physical continuation'):
                    console.run()
            prefix = ['observer-start', 'observer-close'] if level == 2 else []
            self.assertEqual(events, prefix + ['trace', 'selector-close', 'terminate'])
            self.assertEqual(start.call_count, 1)
            self.assertEqual(guest.poll(), -15)
            self.assertTrue(guest.stdin.closed and guest.stdout.closed)
            self.assertIn(b'efi run --runtime 2 /efi/MmuHandoff.efi 1\n', guest.stdin.sent)
            failure_capture.assert_called_once()

    def test_untraced_el1_return_keeps_matching_handoff_state_and_cleans_guest(self):
        self.exercise_return(1)

    def test_el2_return_reaps_the_observer_before_reading_failure_state(self):
        self.exercise_return(2)


if __name__ == '__main__':
    unittest.main()
