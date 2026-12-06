#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run installer transactions on disposable copies of a QEMU fixture disk."""

import argparse
import asyncio
from contextlib import ExitStack, asynccontextmanager, closing
import hashlib
import hmac
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import uuid

from auxinstall_provider import (Catalog, CHUNK, MANIFEST, Provider, ProviderEOF,
                                 compact, file_name)


UTILS = Path(__file__).resolve().parent
MOUNT = "/run/auxinstall/files"
AUXFS = "exec:auxfs --mount " + MOUNT
STATUS = "localabstract:auxinstall.status.v1"


def uint(value):
    return type(value) is int and 0 <= value < 1 << 64


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


class Events:
    def __init__(self, command, install_id, report=None):
        self.command = command
        self.install_id = install_id
        self.seq = -1
        self.code = None
        self.report = report
        self.attested_code = None
        self.preflight_code = None

    def line(self, raw):
        check(len(raw) + 1 <= 8192, "oversize event")
        event = json.loads(raw.decode("utf-8"))
        check(isinstance(event, dict) and type(event.get("v")) is int and event["v"] == 1,
              "invalid event version")
        check(self.code is None, "event after final result")
        check("install_id" in event, f"event missing install_id: {event!r}")
        ident = event["install_id"]
        check(ident == self.install_id or (ident is None and self.command == "preflight"),
              "event identifies the wrong transaction")
        seq = event["seq"]
        check(uint(seq) and seq > self.seq, "event sequence did not increase")
        self.seq = seq
        kind = event["t"]
        check(self.attested_code is None or kind == "result", "expected result after attestation")
        if kind == "step":
            check(event["id"] in ("preflight", "prepare", "partition", "write", "verify",
                                  "windows", "set_active", "complete"), "unknown step")
            check(event["state"] in ("pending", "running", "done", "failed"), "unknown step state")
        elif kind == "progress":
            check(uint(event["done"]) and uint(event["total"]) and event["done"] <= event["total"],
                  "invalid progress counters")
        elif kind == "log":
            check(event["level"] in ("debug", "info", "warn", "error")
                  and isinstance(event["msg"], str), "invalid log event")
        elif kind == "attest":
            phase = event["phase"]
            check(ident == self.install_id and
                  ((phase == "preflight" and self.command == "preflight" and self.preflight_code is None)
                   or (phase == "result" and self.command in ("preflight", "install", "resume"))),
                  "unexpected attestation phase or install id")
            serial, mac = event["board_serial_sha256"], event["mac"]
            check(all(isinstance(s, str) and re.fullmatch("[0-9a-f]{64}", s)
                      for s in (serial, mac)), "invalid attestation digest")
            code = event["result_code"]
            check(type(code) is int and -(1 << 31) <= code < (1 << 31)
                  and uint(event["journal_seq"]), "invalid attestation counters")
            if self.report:
                check(serial == self.report["board_serial_sha256"], "wrong attested serial digest")
                message = (b"AUXATTEST1" + bytes([1 if phase == "preflight" else 2])
                           + uuid.UUID(ident).bytes + bytes.fromhex(serial)
                           + struct.pack(">iQQ", code, event["journal_seq"], seq))
                key = bytes.fromhex(self.report["test_report_key"])
                check(len(key) == 32 and hmac.compare_digest(hmac.digest(key, message, "sha256"),
                                                              bytes.fromhex(mac)), "bad report MAC")
            if phase == "preflight":
                self.preflight_code = code
            else:
                self.attested_code = code
        elif kind == "result":
            code = event["code"]
            check(uint(code) and code in (0, *range(2, 13)) and event["ok"] is (code == 0),
                  "inconsistent result")
            if self.preflight_code is not None or (code == 0 and self.command == "preflight"):
                check(self.preflight_code == code, "missing or inconsistent preflight attestation")
            if self.attested_code is not None or (code == 0 and self.command in ("install", "resume")):
                check(self.attested_code == code, "missing or inconsistent result attestation")
            self.code = code
        else:
            raise ValueError(f"unknown event type {kind!r}")


class Adb:
    def __init__(self, state, port):
        self.state = state
        self.socket = state.parent / "adb.sock"
        self.report = None
        self.serial = f"127.0.0.1:{port}"
        self.exe = os.environ.get("ADB", "adb")
        self.env = dict(os.environ, HOME=str(state), ANDROID_USER_HOME=str(state),
                        ADB_VENDOR_KEYS=str(state / ".android" / "adbkey"),
                        ADB_SERVER_SOCKET=f"localfilesystem:{self.socket}", ADB_MDNS_AUTO_CONNECT="0")

    def client(self, *args, check=True):
        return subprocess.run([self.exe, *args], cwd=self.state, env=self.env, check=check,
                              capture_output=True, stdin=subprocess.DEVNULL, timeout=15)

    async def connect(self, guest, server):
        async with asyncio.timeout(90):
            while guest.poll() is None and server.poll() is None:
                if self.socket.is_socket():
                    await asyncio.to_thread(self.client, "connect", self.serial, check=False)
                    state = await asyncio.to_thread(self.client, "-s", self.serial, "get-state", check=False)
                    if state.stdout.strip() == b"device":
                        return
                    await asyncio.to_thread(self.client, "reconnect", "offline", check=False)
                await asyncio.sleep(0.3)
        raise RuntimeError("guest or private ADB server exited")

    @asynccontextmanager
    async def stream(self, destination):
        # ADB smart socket: pin every service to this QEMU TCP transport.
        reader, writer = await asyncio.open_unix_connection(str(self.socket))
        try:
            async with asyncio.timeout(15):
                for name in ("host:transport:" + self.serial, destination):
                    data = name.encode()
                    writer.write(f"{len(data):04x}".encode() + data)
                    await writer.drain()
                    status = await reader.readexactly(4)
                    if status == b"FAIL":
                        n = int(await reader.readexactly(4), 16)
                        raise RuntimeError(f"{destination}: {(await reader.readexactly(n))!r}")
                    check(status == b"OKAY", "bad ADB server reply")
            yield reader, writer
        finally:
            writer.close()
            await writer.wait_closed()

    async def command(self, verb, install_id, allow_results=()):
        cmd = f"shell,v2,raw:auxinstall {verb}"
        if verb in ("preflight", "install", "resume"):
            cmd += " --manifest " + MANIFEST
        events = Events(verb, install_id, self.report)
        pending = bytearray()
        diagnostics = bytearray()
        async with self.stream(cmd + " --json") as (reader, _):
            async with asyncio.timeout(120):
                while True:
                    channel, size = struct.unpack("<BI", await reader.readexactly(5))
                    check(size <= CHUNK, "oversize shell_v2 packet")
                    data = await reader.readexactly(size)
                    if channel == 3:
                        exit_code = data[0] if size == 1 else None
                        check(size == 1 and not pending and
                              (events.code == exit_code or exit_code in allow_results),
                              f"{verb}: missing or mismatched result/exit ({data.hex()})")
                        result = events.code if events.code is not None else exit_code
                        check(result == 0 or result in allow_results,
                              f"{verb}: result code {result}")
                        check(not await reader.read(1), "data after shell_v2 exit")
                        print(f"PASS {verb} result={result} seq={events.seq}", flush=True)
                        return result
                    if channel == 2:
                        diagnostics.extend(data)
                        del diagnostics[:-512]
                        print(f"{verb} stderr: {data.decode(errors='replace')}", flush=True)
                        continue
                    check(channel == 1, "unexpected shell_v2 channel")
                    pending.extend(data)
                    while b"\n" in pending:
                        line, _, rest = pending.partition(b"\n")
                        pending = rest
                        events.line(line)
                    check(len(pending) < 8192, "unterminated event")
        raise RuntimeError(f"{verb}: no exit frame, stderr {diagnostics!r}")

    async def status(self, install_id):
        async with asyncio.timeout(15), self.stream(STATUS) as (reader, writer):
            writer.write(compact(dict(v=1, op="status", install_id=install_id)) + b"\n")
            await writer.drain()
            line = await reader.readuntil(b"\n")
            check(len(line) <= 8192 and not await reader.read(1), "invalid status response length")
            msg = json.loads(line.decode())
            check(msg.get("ok") is True and type(msg.get("v")) is int and msg["v"] == 1
                  and msg["install_id"] == install_id and uint(msg["event_seq"]),
                  "invalid or stale status response")
            return msg

    async def wait_manifest(self, expected):
        while True:
            result = await asyncio.to_thread(
                self.client, "-s", self.serial, "shell", "-T", "cat",
                f"{MOUNT}/{MANIFEST}", check=False)
            if result.returncode == 0 and result.stdout == expected:
                return
            await asyncio.sleep(0.2)


@asynccontextmanager
async def providing(adb, catalog, before_read=None, *, expected_eof=None):
    async with adb.stream(AUXFS) as (reader, writer):
        provider = Provider(catalog, before_read)
        closing = False

        async def serve():
            nonlocal closing
            try:
                await provider.serve(reader, writer)
            except ProviderEOF:
                if not closing and (expected_eof is None or
                                    not expected_eof.is_set()):
                    raise
            except ValueError as error:
                if (expected_eof is None or not expected_eof.is_set() or
                        not str(error).startswith("invalid AUXP request header")):
                    raise

        async with asyncio.TaskGroup() as group:
            task = group.create_task(serve())
            try:
                async with asyncio.timeout(30):
                    await provider.ready.wait()
                    await adb.wait_manifest(catalog.manifest)
                yield
            finally:
                closing = True
                task.cancel()


async def transaction(adb, catalog, target, reconnect, abort):
    ident = catalog.install_id
    check(str(uuid.UUID(ident)) == ident, "noncanonical manifest UUID")
    armed = False
    cut = asyncio.Event()

    async def interrupt(name, offset, length):
        if armed and name == target and offset >= CHUNK and length:
            cut.set()
            await asyncio.Future()  # Hold this READ until the transport closes.

    async with providing(adb, catalog, interrupt, expected_eof=cut):
        await adb.command("preflight", ident)
        armed = True
        install = asyncio.create_task(adb.command("install", ident, (6,)))
        try:
            async with asyncio.timeout(120):
                trigger = asyncio.create_task(cut.wait())
                try:
                    done, _ = await asyncio.wait((install, trigger), return_when=asyncio.FIRST_COMPLETED)
                    if install in done:
                        result = await install
                        if result == 6 and not cut.is_set():
                            cut.set()
                            await asyncio.wait((trigger,), timeout=1)
                        if result != 6:
                            raise ValueError("install finished before disconnect")
                finally:
                    trigger.cancel()
                    await asyncio.gather(trigger, return_exceptions=True)
                await asyncio.to_thread(adb.client, "disconnect", adb.serial)
                try:
                    result = await install
                except (asyncio.IncompleteReadError, ConnectionError):
                    pass
                else:
                    if result != 6:
                        raise ValueError("install reported success despite a withheld READ")
        finally:
            install.cancel()
            await asyncio.gather(install, return_exceptions=True)

    await reconnect()
    async with asyncio.timeout(30):
        while True:
            status = await adb.status(ident)
            if status["state"] != "running":
                break
            await asyncio.sleep(0.2)
    check(status["state"] == "interrupted" and status["result"] is None, "transaction did not pause")
    if abort:
        await adb.command("abort", ident)
    else:
        resume_done = asyncio.Event()
        resume_done.set()
        async with providing(adb, catalog, expected_eof=resume_done):
            await adb.command("resume", ident)
    final = await adb.status(ident)
    check(final["state"] == ("aborted" if abort else "completed"), "wrong terminal state")
    check(type(final["result"]) is int and final["result"] == (11 if abort else 0),
          "wrong durable result")
    check(final["event_seq"] > status["event_seq"], "transaction sequence did not advance")


def digest_region(disk, offset, size):
    check(offset + size <= disk.stat().st_size, "expected region outside fixture disk")
    digest = hashlib.sha256()
    with disk.open("rb") as stream:
        stream.seek(offset)
        while size:
            block = stream.read(min(CHUNK, size))
            check(block, "short disk read")
            digest.update(block)
            size -= len(block)
    return digest.hexdigest()


def child(stack, args, log, state, env):
    stream = stack.enter_context(log.open("wb"))
    proc = subprocess.Popen(args, cwd=state, env=env, stdin=subprocess.DEVNULL,
                            stdout=stream, stderr=subprocess.STDOUT)

    def stop():
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    stack.callback(stop)
    return proc


async def run_guest(args, state, disk, test, trust_key=None, report_key=None,
                    fixture_wrap=None, fixture_stage=None, board_serial=None):
    with ExitStack() as stack:
        with closing(socket.socket()) as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        adb = Adb(state, port)
        (state / ".android").mkdir()
        adb.socket.unlink(missing_ok=True)
        stack.callback(adb.socket.unlink, missing_ok=True)
        adb.client("keygen", str(state / ".android" / "adbkey"))
        shutil.copyfile(state / ".android" / "adbkey.pub", state / "adbkey.pub")
        stack.callback((state / ".android" / "adbkey").unlink, missing_ok=True)
        stack.callback((state / ".android" / "adbkey.pub").unlink, missing_ok=True)
        stack.callback((state / "adbkey.pub").unlink, missing_ok=True)
        env = dict(adb.env, O=str(args.build), ADBD_TCP_STATE=str(state),
                   ADB_KEYS=str(state / "adbkey.pub"))
        if trust_key is not None:
            env["AUXINSTALL_TRUST_KEY"] = str(trust_key)
        if report_key is not None:
            env["AUXINSTALL_REPORT_KEY"] = str(report_key)
        if fixture_wrap is not None:
            env["AUXINSTALL_FIXTURE_WRAP"] = str(fixture_wrap)
        if fixture_stage is not None:
            env["AUXINSTALL_FIXTURE_STAGE"] = str(fixture_stage)
        if board_serial is not None:
            env["AUXINSTALL_BOARD_SERIAL"] = board_serial
        if disk:
            env.update(AUXINSTALL_QEMU=env.get("QEMU", "qemu-system-aarch64"),
                       AUXINSTALL_DISK=str(disk).replace(",", ",,"),
                       QEMU=str(UTILS / "fixtures/auxinstall/qemu-with-disk.sh"))
        guest = child(stack, [args.launcher, "--no-build", "--port", str(port)],
                      state / "serial.log", state, env)
        server = child(stack, [adb.exe, "--one-device", adb.serial, "-L",
                               f"localfilesystem:{adb.socket}", "server", "nodaemon"],
                       state / "adb.log", state, env)

        async def reconnect():
            await adb.connect(guest, server)
        await reconnect()
        await test(adb, reconnect)


async def main(args):
    if args.wire:
        from auxinstall_wire_test import replay
        state = Path(tempfile.mkdtemp(prefix="wire-", dir=args.output))
        try:
            await run_guest(args, state, None, replay)
        finally:
            (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)
        return
    with ExitStack() as stack:
        root = args.bundle
        if root is None:
            scratch = stack.enter_context(tempfile.TemporaryDirectory(dir=args.output))
            root = Path(scratch) / "bundle"
            subprocess.run([sys.executable, UTILS / "fixtures/auxinstall/prepare.py", root],
                           check=True)
        case = json.loads((root / "case.json").read_text())
        catalog = Catalog(root, stack)
        item = file_name(case["interrupt_file"])
        check(item in catalog.files and catalog.files[item][1] > CHUNK, "need a multi-chunk target")
        seed = root / file_name(case["disk"])
        check(seed.is_file(), "need a regular QEMU disk fixture")
        offset, size, expected = (case[k] for k in ("offset", "size", "sha256"))
        check(uint(offset) and uint(size) and size > 0, "invalid readback range")
        check(digest_region(seed, offset, size) != expected, "target already contains expected bytes")
        for abort in (False, True):
            state = Path(tempfile.mkdtemp(prefix="abort-" if abort else "resume-", dir=args.output))
            disk = state / "disk.raw"
            try:
                shutil.copyfile(seed, disk)

                async def test(adb, reconnect):
                    adb.report = case.get("test_attestation")
                    await transaction(adb, catalog, item, reconnect, abort)
                await run_guest(args, state, disk, test, root / "manifest.pub",
                                root / "report.key", root / "wrap", root / "stage",
                                case.get("board_serial"))
                if not abort:
                    actual = digest_region(disk, offset, size)
                    check(actual == expected, f"partition readback mismatch: {actual}")
                    print(f"PASS target readback offset={offset} bytes={size} sha256={actual}", flush=True)
            finally:
                disk.unlink(missing_ok=True)
                (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--bundle", type=Path)
    mode.add_argument("--wire", action="store_true")
    parser.add_argument("--launcher", type=Path, default=UTILS / "run-adbd-tcp-qemu.sh")
    args = parser.parse_args()
    args.build, args.output, args.launcher = (path.resolve() for path in (args.build, args.output, args.launcher))
    args.output.mkdir(parents=True, exist_ok=True)
    asyncio.run(main(args))
