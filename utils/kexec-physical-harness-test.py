#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise complete-line, debugger-stop and reset-event harness waits."""

import os
from pathlib import Path
import signal
import struct
import subprocess
import tempfile
import time
import unittest


SCRIPT = Path(os.environ.get("KEXEC_SCRIPT", Path(__file__).with_name("run-kexec-physical-tests.sh")))


FAKE_QEMU = r'''
import json
import os
import re
import signal
import socket
import sys
import threading
import time

args = sys.argv[1:]
scenario = os.environ.get("FAKE_SCENARIO", "split")
paused = "-S" in args
pidfile = None
serial_path = None
qmp_path = None
dumpdtb = None
index = 0
while index < len(args):
    value = args[index + 1] if index + 1 < len(args) else None
    if args[index] == "-pidfile":
        pidfile = value
        index += 2
    elif args[index] == "-serial" and value and value.startswith("file:"):
        serial_path = value[5:]
        index += 2
    elif args[index] == "-qmp" and value and value.startswith("unix:"):
        qmp_path = value[5:].split(",", 1)[0]
        index += 2
    elif args[index] == "-machine" and value and value.startswith("dumpdtb="):
        dumpdtb = value[len("dumpdtb="):]
        index += 2
    else:
        index += 1
if dumpdtb:
    with open(dumpdtb, "wb") as handle:
        handle.write(b"fake-dtb")
    sys.exit(0)
if "-daemonize" not in args:
    sys.exit(0)

serial = os.open(serial_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
server = None
if qmp_path:
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        os.unlink(qmp_path)
    except FileNotFoundError:
        pass
    server.bind(qmp_path)
    server.listen(1)

pid = os.fork()
if pid:
    if server is not None:
        server.close()
    with open(pidfile, "w") as handle:
        handle.write(str(pid))
    os._exit(0)
os.setsid()

lock = threading.Lock()
qmp_conn = None
def emit(text):
    with lock:
        os.write(serial, text.encode())

def send_event():
    with lock:
        if qmp_conn is None:
            return
        try:
            qmp_conn.sendall(b'{"event":"RESET","data":{}}\n')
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

bound = threading.Event()
guest_start = threading.Event()
stopped = threading.Event()
resume_after_stop = threading.Event()
def qmp_reply(conn, message, response):
    if "id" in message:
        response = dict(response)
        response["id"] = message["id"]
    with lock:
        try:
            conn.sendall((json.dumps(response) + "\n").encode())
        except OSError:
            pass

def qmp_server():
    global qmp_conn
    bound.set()
    connection_id = 0
    while True:
        try:
            conn, _ = server.accept()
        except OSError:
            return
        connection_id += 1
        with lock:
            qmp_conn = conn
        try:
            conn.sendall(b'{"QMP":{"version":{}}}\n')
            if scenario == "reset-early":
                conn.sendall(b'{"event":"RESET","data":{}}\n')
        except OSError:
            close_qmp()
            continue
        buffer = b""
        while True:
            try:
                data = conn.recv(4096)
            except OSError:
                break
            if not data:
                break
            buffer += data
            close_after = False
            while b"\n" in buffer:
                line, buffer = buffer.split(b"\n", 1)
                try:
                    message = json.loads(line)
                except Exception:
                    continue
                command = message.get("execute")
                if command == "qmp_capabilities":
                    qmp_reply(conn, message, {"return": {}})
                    if scenario == "reset-disconnect" and not paused and connection_id == 1:
                        close_after = True
                        break
                elif command == "cont":
                    qmp_reply(conn, message, {"return": {}})
                    if stopped.is_set():
                        stopped.clear()
                        resume_after_stop.set()
                    else:
                        guest_start.set()
                elif command == "stop":
                    stopped.set()
                    qmp_reply(conn, message, {"return": {}})
                elif command == "query-status":
                    qmp_reply(conn, message, {"return": {
                        "status": "running", "singlestep": False, "running": True,
                    }})
                elif command == "quit":
                    qmp_reply(conn, message, {"return": {}})
                    os._exit(0)
            if close_after:
                break
        close_qmp()

if qmp_path:
    threading.Thread(target=qmp_server, daemon=True).start()
    bound.wait(2)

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
        if not guest_start.wait(10):
            os._exit(2)
    emit("[    1.000000]   INFO: KEXEC_RUNTIME_PSCI_EXPECTED: x0=0x84000009 x1=0\r\n")
    boot = "[    2.000000]   INFO: boot-serial: initialized boot serial driver pl011@9000000\r\n"
    if scenario in ("reset-single", "reset-no-event", "reset-early", "reset-loop",
                    "reset-disconnect", "reset-missing-first-second", "reset-stale-pre"):
        emit(boot)
    prefix = "[    1.000000]   INFO: KEXEC_RUNTIME_FAULT mode=1"
    rest = " state=0x4e000000 vectors=0x4de11800 probe=0x4de00000-0x4de00020\r\n"
    if scenario == "split":
        emit(prefix)
        time.sleep(0.3)
        emit(rest)
    elif scenario == "reset-stale-pre":
        sync_wait_ready()
        send_event()
        emit(prefix + rest)
        emit(boot)
        sync_done()
    else:
        emit(prefix + rest)
    if scenario == "reset-single":
        resume_after_stop.wait(10)
        send_event()
        emit(boot)
    elif scenario == "reset-loop":
        resume_after_stop.wait(10)
        for _ in range(3):
            send_event()
            emit(boot)
    elif scenario in ("reset-no-event", "reset-early"):
        resume_after_stop.wait(10)
        emit(boot)
        emit(boot)
    elif scenario == "reset-disconnect":
        close_qmp()
    elif scenario == "reset-missing-first-second":
        resume_after_stop.wait(10)
        emit(boot)
        emit(prefix + rest)
        send_event()
    threading.Event().wait(30)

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
values = {
    0: 0x544c465452585541,
    8: 1,
    24: 4,
    32: (0x25 << 26) | 4,
    40: 0x4de00008,
    48: 0xbeefdeadbeefdead,
    120: 0x13579bdf2468ace0,
    272: 0x1515,
    288: 0x1717171717171717,
    400: 0,
    408: 0,
    420: 1,
}
state = None
for index, arg in enumerate(args):
    match = re.search(r"monitor xp /(\d)gx (0x[0-9a-fA-F]+|\d+)", arg)
    if match:
        count = int(match.group(1))
        token = match.group(2)
        address = int(token, 16 if token.startswith("0x") else 10)
        if state is None:
            state = address
        offset = address - state
        first = values.get(offset, 0)
        if count == 1:
            print(f"{address:016x}: 0x{first:016x}")
        else:
            second = values.get(offset + 8, 0)
            print(f"{address:016x}: 0x{first:016x} 0x{second:016x}")
print("pc             0x000000004de11488")
print("0x4de11488:\t0xd503205f")
'''


FAKE_DTC = r'''
import sys
for index, arg in enumerate(sys.argv):
    if arg == "-o" and index + 1 < len(sys.argv):
        source = sys.argv[-1]
        target = sys.argv[index + 1]
        if source != target:
            open(target, "wb").write(open(source, "rb").read())
        sys.exit(0)
'''


class HarnessWaitTest(unittest.TestCase):
    def run_case(self, scenario, fault_mode, env=None, timeout="2",
                 delayed_observer=False):
        output = Path(os.environ.get("O", "build-agent2"))
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="kexec-harness-", dir=output) as temporary:
            directory = Path(temporary)
            bin_dir = directory / "bin"
            build_dir = directory / "build"
            bin_dir.mkdir()
            build_dir.mkdir()
            (build_dir / "kernel.kern").write_bytes(b"fake")
            (build_dir / "kernel.elf").write_bytes(b"fake")
            (build_dir / "test-initramfs.cpio").write_bytes(b"fake")
            (build_dir / "utils").mkdir()
            dump_log = build_dir / "utils" / "dump-log"
            dump_log.write_text("#!/bin/sh\nexit 0\n")
            dump_log.chmod(0o755)
            retained = build_dir / "kernel" / "uefi" / "retained"
            retained.mkdir(parents=True)
            image = bytearray(0x2000)
            struct.pack_into("<II", image, 0x1488, 0xd503205f, 0x17ffffff)
            (retained / "image.bin").write_bytes(image)
            qemu_impl = directory / "fake_qemu.py"
            qemu_impl.write_text(FAKE_QEMU)
            qemu = bin_dir / "qemu-system-aarch64"
            qemu.write_text(
                "#!/bin/bash\n"
                f"exec -a qemu-system-aarch64 python3 {qemu_impl} \"$@\"\n"
            )
            qemu.chmod(0o755)
            gdb = bin_dir / "gdb"
            gdb.write_text("#!/usr/bin/env python3\n" + FAKE_GDB)
            gdb.chmod(0o755)
            dtc = bin_dir / "dtc"
            dtc.write_text("#!/usr/bin/env python3\n" + FAKE_DTC)
            dtc.chmod(0o755)
            environment = os.environ.copy()
            environment["PATH"] = str(bin_dir) + os.pathsep + environment.get("PATH", "")
            environment["O"] = str(build_dir)
            environment["SKIP_BUILD"] = "1"
            environment["QEMU"] = str(qemu)
            environment["QEMU_ACCEL"] = "kvm"
            environment["KEXEC_RUNTIME_FAULT"] = fault_mode
            environment["KEXEC_FAULT_TIMEOUT"] = timeout
            environment["FAKE_SCENARIO"] = scenario
            if env:
                environment.update(env)
            command = ["bash", str(SCRIPT)]
            if not delayed_observer:
                return subprocess.run(
                    command, cwd=str(SCRIPT.parent.parent),
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, timeout=40, env=environment,
                )
            sync_dir = directory / "sync"
            sync_dir.mkdir()
            for name in ("ready", "go", "done"):
                os.mkfifo(sync_dir / name)
            environment["FAKE_SYNC_DIR"] = str(sync_dir)
            process = subprocess.Popen(
                command, cwd=str(SCRIPT.parent.parent),
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, env=environment, start_new_session=True,
            )
            try:
                fd = os.open(sync_dir / "ready", os.O_RDONLY)
                os.read(fd, 1)
                os.close(fd)
                os.killpg(process.pid, signal.SIGSTOP)
                os.waitpid(process.pid, os.WUNTRACED)
                fd = os.open(sync_dir / "go", os.O_WRONLY)
                os.write(fd, b"1")
                os.close(fd)
                fd = os.open(sync_dir / "done", os.O_RDONLY)
                os.read(fd, 1)
                os.close(fd)
                os.killpg(process.pid, signal.SIGCONT)
                stdout, _stderr = process.communicate(timeout=40)
            except BaseException:
                try:
                    os.killpg(process.pid, signal.SIGCONT)
                except OSError:
                    pass
                process.kill()
                raise
            return subprocess.CompletedProcess(
                process.args, process.returncode, stdout, ""
            )

    def test_split_checkpoint_line_waits_for_complete_record(self):
        result = self.run_case("split", "before", timeout="5")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KEXEC_RUNTIME_FAULT_PASS: mode=before", result.stdout)

    def test_delayed_fault_waits_for_terminal_loop_stop(self):
        result = self.run_case("delayed", "before", env={
            "FAKE_GDB_REQUIRE_BREAK": "1", "FAKE_GDB_DELAY": "0.25",
        }, timeout="6")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KEXEC_RUNTIME_FAULT_PASS: mode=before", result.stdout)

    def test_reset_requires_qmp_reset_event(self):
        result = self.run_case("reset-no-event", "reset", timeout="3")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("PSCI conduit did not reset", result.stdout)

    def test_reset_event_loop_reports_expected_psci_call(self):
        result = self.run_case("reset-loop", "reset", timeout="5")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KEXEC_RUNTIME_FAULT_PASS: mode=reset", result.stdout)
        self.assertIn("psci_expected=0x84000009", result.stdout)

    def test_reset_single_immediate_event_passes(self):
        result = self.run_case("reset-single", "reset", timeout="5")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KEXEC_RUNTIME_FAULT_PASS: mode=reset", result.stdout)
        self.assertIn("rebooted=1", result.stdout)

    def test_nested_single_immediate_reset_passes(self):
        result = self.run_case("reset-single", "nested", timeout="5")
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("KEXEC_RUNTIME_FAULT_PASS: mode=nested", result.stdout)
        self.assertIn("rebooted=1 nested=1", result.stdout)

    def test_reset_early_event_and_later_boot_do_not_satisfy_handoff(self):
        result = self.run_case("reset-early", "reset", timeout="3")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("PSCI conduit did not reset", result.stdout)

    def test_reset_disconnect_fails_promptly_with_live_guest(self):
        start = time.monotonic()
        result = self.run_case("reset-disconnect", "reset", timeout="10")
        elapsed = time.monotonic() - start
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("QMP monitor disconnected before the PSCI reset", result.stdout)
        self.assertLess(elapsed, 6.0)

    def test_reset_missing_first_real_second_fails(self):
        result = self.run_case("reset-missing-first-second", "reset", timeout="5")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("first reboot", result.stdout)

    def test_reset_stale_event_before_checkpoint_fails(self):
        result = self.run_case("reset-stale-pre", "reset", timeout="5",
                               delayed_observer=True)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("first reboot", result.stdout)


if __name__ == "__main__":
    unittest.main()
