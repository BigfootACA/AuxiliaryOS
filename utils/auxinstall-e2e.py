#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run installer transactions on disposable copies of a QEMU fixture disk."""

import argparse
import asyncio
from contextlib import AsyncExitStack, ExitStack, asynccontextmanager, closing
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
BUSY = 8
TRANSACTION = 9  # a transaction that does not allow the command
BUSY_REPLY = b'{"v":1,"ok":false,"error":16}\n'
SHELL_SESSIONS = 3  # what the service lets the shell user hold at once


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
        self.notes = []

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
            self.notes.append(f"{event['level']}: {event['msg']}")
            if event["level"] in ("warn", "error"):
                print(f"{self.command} {event['level']}: {event['msg']}", flush=True)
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

    def client(self, *args, check=True, timeout=15):
        return subprocess.run([self.exe, *args], cwd=self.state, env=self.env, check=check,
                              capture_output=True, stdin=subprocess.DEVNULL, timeout=timeout)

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
                              f"{verb}: missing or mismatched result/exit ({data.hex()}), "
                              f"last log events {events.notes[-4:]}")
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

    async def busy(self, verb):
        # One worker at a time: the service refuses a second command with the busy exit code.
        reply = bytearray()
        async with self.stream(f"shell,v2,raw:auxinstall {verb} --manifest {MANIFEST} --json") as (reader, _):
            async with asyncio.timeout(30):
                while True:
                    channel, size = struct.unpack("<BI", await reader.readexactly(5))
                    check(size <= CHUNK, "oversize shell_v2 packet")
                    data = await reader.readexactly(size)
                    if channel == 3:
                        check(size == 1 and data[0] == BUSY, f"{verb}: expected the busy exit code, got {data.hex()}")
                        break
                    if channel == 1:
                        reply.extend(data)
        check(bytes(reply) == BUSY_REPLY, f"{verb}: unexpected busy reply {bytes(reply)!r}")
        print(f"PASS {verb} refused while a worker is active", flush=True)

    async def stall_status(self, install_id):
        # A peer that sends nothing must neither block other clients nor be kept forever.
        async with self.stream(STATUS) as (reader, _):
            started = asyncio.get_running_loop().time()
            msg = await asyncio.wait_for(self.status(install_id), 3)
            check(msg["install_id"] == install_id, "status answered for another transaction")
            async with asyncio.timeout(15):
                data = await reader.read()
            waited = asyncio.get_running_loop().time() - started
            check(data == b"" and waited < 12, f"the stalled status client was kept for {waited:.1f}s")
        print("PASS a stalled status client blocks nobody and is dropped", flush=True)

    async def hang_up(self, install_id, rounds=8):
        # Clients that leave before the answer is written must not take the service down.
        request = compact(dict(v=1, op="status", install_id=install_id)) + b"\n"
        for _ in range(rounds):
            async with self.stream(STATUS) as (_, writer):
                writer.write(request)
                await writer.drain()
        await asyncio.wait_for(self.status(install_id), 3)
        print(f"PASS the service survives {rounds} status clients that hang up", flush=True)

    async def flood_status(self, install_id, clients=10):
        # Idle clients of the shell user hold only their share of the sessions; the others are refused at once.
        async def idle(reader):
            try:
                return await asyncio.wait_for(reader.read(), 3)
            except TimeoutError:
                return None

        async with AsyncExitStack() as stack:
            streams = [await stack.enter_async_context(self.stream(STATUS)) for _ in range(clients)]
            replies = await asyncio.gather(*(idle(reader) for reader, _ in streams))
            held = [reader for (reader, _), reply in zip(streams, replies) if reply is None]
            refused = [reply for reply in replies if reply == BUSY_REPLY]
            check(len(held) == SHELL_SESSIONS and len(refused) == clients - len(held),
                  f"{len(held)} idle clients held a session, {len(refused)} were refused: {replies!r}")
            # The held sessions are dropped by the request timeout and then free again.
            async with asyncio.timeout(15):
                dropped = await asyncio.gather(*(reader.read() for reader in held))
            check(all(data == b"" for data in dropped), "an idle client got data instead of being dropped")
        await asyncio.wait_for(self.status(install_id), 3)
        print(f"PASS an idle flood of {clients} clients holds {SHELL_SESSIONS} sessions and is refused beyond", flush=True)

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

    async def wait_mount_idle(self):
        # The service mounts one provider at a time, through a relay process of its own that reaps its
        # mount helper. Wait until only the service itself is left; a shell-side client of an older,
        # disconnected transport may linger without holding anything.
        async with asyncio.timeout(20):
            while True:
                result = await asyncio.to_thread(self.client, "-s", self.serial, "shell", "-T", "ps", check=False)
                rows = [line.split() for line in result.stdout.decode(errors="replace").splitlines()[1:]]
                # The service reaps finished children when it next wakes, so zombies do not count.
                live = [row[2:] for row in rows if len(row) > 2 and row[1] != "Z"]
                if result.returncode == 0 and live.count(["auxinstall"]) == 1:
                    return
                await asyncio.sleep(0.2)


@asynccontextmanager
async def providing(adb, catalog, before_read=None, *, expected_eof=None, tamper=None,
                    wait_ready=True):
    async with adb.stream(AUXFS) as (reader, writer):
        provider = Provider(catalog, before_read, tamper)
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
                if wait_ready:
                    async with asyncio.timeout(30):
                        await provider.ready.wait()
                        await adb.wait_manifest(catalog.manifest)
                yield provider
            finally:
                closing = True
                task.cancel()


async def transaction(adb, catalog, target, reconnect, abort, newer=None):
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
                        raise ValueError(f"install finished with {await install} before the withheld READ")
                finally:
                    trigger.cancel()
                    await asyncio.gather(trigger, return_exceptions=True)
                for verb in ("resume", "install", "preflight"):
                    await adb.busy(verb)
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
    if not abort:
        await adb.stall_status(ident)
        await adb.hang_up(ident)
        await adb.flood_status(ident)
    if abort:
        await adb.command("abort", ident)
    else:
        resume_done = asyncio.Event()
        resume_done.set()
        async with providing(adb, catalog, expected_eof=resume_done):
            # An unfinished transaction is resumed or aborted, never replaced by a new install.
            await adb.command("install", ident, (TRANSACTION,))
            await adb.command("resume", ident)
    final = await adb.status(ident)
    check(final["state"] == ("aborted" if abort else "completed"), "wrong terminal state")
    check(type(final["result"]) is int and final["result"] == (11 if abort else 0),
          "wrong durable result")
    check(final["event_seq"] > status["event_seq"], "transaction sequence did not advance")
    if newer is not None and not abort:
        await install_again(adb, newer, final, catalog)


async def install_again(adb, newer, first, older):
    ident = newer.install_id
    done = asyncio.Event()
    done.set()
    # The floor stands at the version just installed, so the mount helper refuses that manifest. Its relay
    # must then end on the guest, whatever the host does with its stream, and leave the slot to the next mount.
    # exec: merges stderr into stdout, so discard the relay's rejection diagnostic here.
    await adb.wait_mount_idle()
    async with adb.stream(adb.auxfs + " 2>/dev/null") as (reader, writer):
        provider = Provider(older)
        serving = asyncio.create_task(provider.serve(reader, writer))
        try:
            async with asyncio.timeout(20):
                await provider.ready.wait()  # the helper started and asked for the file table
            await adb.wait_mount_idle()
        finally:
            serving.cancel()
            (outcome,) = await asyncio.gather(serving, return_exceptions=True)
        check(isinstance(outcome, (asyncio.CancelledError, ProviderEOF)), f"the provider failed: {outcome!r}")
    print("PASS a manifest below the floor frees the mount relay", flush=True)
    # A finished transaction must not block the next one: the install above the floor mounts on the
    # freed relay and gets a journal of its own.
    async with providing(adb, newer, expected_eof=done):
        await adb.command("install", ident)
    second = await adb.status(ident)
    check(second["state"] == "completed" and second["result"] == 0, "the second install did not complete")
    check(second["event_seq"] < first["event_seq"], "the second install appended to the finished journal")
    print("PASS a second install above the floor runs in a new journal", flush=True)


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
                    fixture_wrap=None, fixture_stage=None, board_serial=None, slot_suffix=None,
                    journal=None, removable_disk=None):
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
        if slot_suffix is not None:
            env["AUXINSTALL_SLOT_SUFFIX"] = slot_suffix
        if journal is not None:
            env["AUXINSTALL_JOURNAL"] = str(journal)
        if disk:
            env.update(AUXINSTALL_QEMU=env.get("QEMU", "qemu-system-aarch64"),
                       AUXINSTALL_DISK=str(disk).replace(",", ",,"),
                       QEMU=str(UTILS / "fixtures/auxinstall/qemu-with-disk.sh"))
        if removable_disk is not None:
            env["AUXINSTALL_REMOVABLE_DISK"] = str(removable_disk).replace(",", ",,")
        guest = child(stack, [args.launcher, "--no-build", "--port", str(port)],
                      state / "serial.log", state, env)
        server = child(stack, [adb.exe, "--one-device", adb.serial, "-L",
                               f"localfilesystem:{adb.socket}", "server", "nodaemon"],
                       state / "adb.log", state, env)

        async def reconnect():
            await adb.connect(guest, server)
        await reconnect()
        await test(adb, reconnect)


async def refuse_tampered(args, root, case, catalog, item, seed):
    # A provider that changes bytes after the digest pass must not get them onto the disk.
    offsets, size = case["offsets"], case["size"]
    state = Path(tempfile.mkdtemp(prefix="tamper-", dir=args.output))
    disk = state / "disk.raw"
    gone = asyncio.Event()
    gone.set()

    def tamper(name, offset, data):
        # The digest pass reads on MiB boundaries; this offset is only used by the second chunk.
        if name == item and offset == CHUNK + 16:
            return data[:-1] + bytes([data[-1] ^ 1])
        return data

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog, expected_eof=gone, tamper=tamper):
            await adb.command("preflight", catalog.install_id)
            await adb.command("install", catalog.install_id, (6,))
    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub", root / "report.key",
                        root / "wrap", root / "stage", case.get("board_serial"), "_a")
        first = digest_region(disk, offsets["b"], CHUNK) != digest_region(seed, offsets["b"], CHUNK)
        rest = digest_region(disk, offsets["b"] + CHUNK, size - CHUNK) == \
            digest_region(seed, offsets["b"] + CHUNK, size - CHUNK)
        check(first and rest, "the install did not stop in front of the tampered chunk")
        print("PASS tampered chunk refused before it reached the disk", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def refuse_other_slot(args, root, case, catalog, seed):
    # The board booted the slot an install had recorded as its target: resume must not write the other one.
    offsets, size = case["offsets"], case["size"]
    state = Path(tempfile.mkdtemp(prefix="bound-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            result = await adb.command("resume", catalog.install_id, (5,))
            check(result == 5, f"resume was not refused by policy ({result})")
    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub", root / "report.key",
                        root / "wrap", root / "stage", case.get("board_serial"), "_b",
                        root / case["journal"])
        for slot in "ab":
            check(digest_region(disk, offsets[slot], size) == digest_region(seed, offsets[slot], size),
                  f"slot {slot} was written by a resume of a transaction bound to another slot")
        print("PASS resume refused to write the slot it was not bound to", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def require_serial(args, root, catalog):
    # A board without a provisioned serial must refuse the transaction instead of attesting a default one.
    state = Path(tempfile.mkdtemp(prefix="serial-", dir=args.output))
    case = json.loads((root / "case.json").read_text())
    disk = state / "disk.raw"
    shutil.copyfile(root / file_name(case["disk"]), disk)

    async def test(adb, reconnect):
        async with providing(adb, catalog):
            await adb.command("preflight", catalog.install_id, (2,))
    try:
        await run_guest(args, state, disk, test, root / "manifest.pub", root / "report.key",
                        root / "wrap", root / "stage")
    finally:
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def refuse_lun(args, root, case, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="lun-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        async with providing(adb, catalog):
            result = await adb.command("preflight", catalog.install_id, (5,))
            check(result == 5, f"nonzero manifest target_lun result {result}")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
        print("PASS nonzero manifest target_lun is refused", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def first_install(args, root, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="first-install-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        adb.report = None
        async with providing(adb, catalog):
            await adb.command("install", catalog.install_id, first_install=True)
    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        json.loads((root / "case.json").read_text()).get("board_serial"),
                        "_a", first_install=True, meta_pristine=True)
        print("PASS first-install authorizes auxfs and service together", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def reject_missing_metadata(args, root, catalog, *, removable):
    case = json.loads((root / "case.json").read_text())
    label = "removable metadata" if removable else "missing metadata"
    state = Path(tempfile.mkdtemp(prefix="missing-meta-", dir=args.output))
    disk = state / "disk.raw"
    removable_disk = state / "removable.raw" if removable else None
    if removable_disk is not None:
        shutil.copyfile(root / case["removable_metadata_disk"], removable_disk)
        removable_digest = hashlib.sha256(removable_disk.read_bytes()).digest()

    async def process_ticks(adb):
        script = "sleep 30; cat /proc/1/stat; sleep 30; cat /proc/1/stat"
        result = await asyncio.to_thread(
            adb.client, "-s", adb.serial, "shell", "-T", "sh", "-c", script,
            timeout=70)
        stat_lines = result.stdout.decode(errors="replace").splitlines()
        check(len(stat_lines) == 2, "esysmgr idle tick samples are incomplete")

        def sample(stat_line):
            closing = stat_line.rfind(")")
            check(closing >= 0, "esysmgr stat sample has no command name")
            fields = stat_line[closing + 1:].split()
            check(len(fields) >= 13, "esysmgr stat sample is incomplete")
            try:
                return int(fields[11]) + int(fields[12])
            except ValueError as error:
                raise ValueError("esysmgr stat sample has invalid CPU ticks") from error

        before, after = (sample(line) for line in stat_lines)
        return after - before

    failures = []

    async def test(adb, reconnect):
        install_id = "00000000-0000-0000-0000-000000000000"
        command = ("exec:" + adb.auxfs[len("exec:"):] +
                   " 2>/tmp/auxfs.err; rc=$?; echo $rc >/tmp/auxfs.rc; exit $rc")
        async with adb.stream(command) as (reader, writer):
            provider = Provider(catalog)
            serving = asyncio.create_task(provider.serve(reader, writer))
            refused = False
            try:
                async with asyncio.timeout(30):
                    await provider.ready.wait()
                    await adb.wait_mount_idle()
                    try:
                        await serving
                    except ProviderEOF:
                        refused = True
            finally:
                if not serving.done():
                    serving.cancel()
                await asyncio.gather(serving, return_exceptions=True)
            check(refused, "mount without --first-install did not reject the missing floor")
            check(provider.operations == 0,
                  "the missing floor was rejected before any file request")
        rc = await asyncio.to_thread(
            adb.client, "-s", adb.serial, "shell", "-T", "cat", "/tmp/auxfs.rc",
            check=False)
        err = await asyncio.to_thread(
            adb.client, "-s", adb.serial, "shell", "-T", "cat", "/tmp/auxfs.err",
            check=False)
        check(rc.returncode == 0 and rc.stdout.strip() == b"1",
              f"the relay did not report the rejected helper: {rc.stdout!r}")
        check(b"mount helper rejected or closed the relay" in err.stdout,
              f"the missing floor rejection message is absent: {err.stdout!r}")
        print("PASS mount without --first-install rejects a missing floor", flush=True)
    try:
        await run_guest(args, state, None, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        json.loads((root / "case.json").read_text()).get("board_serial"),
                        "_a", meta_pristine=True)
    finally:
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def refuse_partition_policy(args, root, case, seed, catalogs):
    state = Path(tempfile.mkdtemp(prefix="policy-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        for catalog, label in catalogs:
            async with providing(adb, catalog):
                result = await adb.command("preflight", catalog.install_id, (5,))
                check(result == 5, f"{label} partition preflight result {result}")
                notes = adb.last_events.notes if adb.last_events else []
                check("error: preflight target failed: error 1 (Operation not permitted)"
                      in notes,
                      f"{label} partition rejection did not log the real errno")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
        print("PASS denied and unknown partition labels are refused", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def refuse_removed_targets(args, root, case, seed, catalogs):
    state = Path(tempfile.mkdtemp(prefix="removed-targets-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        for catalog, label in catalogs:
            async with providing(adb, catalog):
                result = await adb.command("preflight", catalog.install_id, (5,))
                check(result == 5, f"{label} partition preflight result {result}")
                notes = adb.last_events.notes if adb.last_events else []
                check("error: preflight target failed: error 1 (Operation not permitted)"
                      in notes,
                      f"{label} partition rejection did not log the real errno")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
        print("PASS super/metadata/misc/cache partition targets are refused", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def refuse_slot_token(args, root, case, seed, catalogs):
    for extra, catalog, expected, label in catalogs:
        state = Path(tempfile.mkdtemp(prefix="slot-token-", dir=args.output))
        disk = state / "disk.raw"

        async def test(adb, reconnect):
            async with providing(adb, catalog):
                result = await adb.command("preflight", catalog.install_id,
                                           (5,) if expected else ())
                check(result == expected,
                      f"{label} preflight result {result}, expected {expected}")

        try:
            status = await adb.status(install_id)
            if status["state"] != "new":
                failures.append("status daemon did not serve the missing metadata device")
        except Exception as error:
            failures.append(f"status daemon connection failed: {error}")
        if not removable:
            try:
                ticks = await process_ticks(adb)
                # Other services may retry their own conditions in this test guest.
                if ticks > 20:
                    failures.append(f"idle esysmgr used {ticks} CPU ticks during a 30-second window")
            except Exception as error:
                failures.append(f"cannot check idle esysmgr CPU ticks: {error}")
        try:
            # Let preflight request the fixture manifest before it rejects the absent floor.
            expected_eof = asyncio.Event()
            expected_eof.set()
            async with providing(adb, catalog, expected_eof=expected_eof,
                                 wait_ready=False):
                async with asyncio.timeout(30):
                    result = await adb.command("preflight", catalog.install_id, (3, 6))
            if result not in (3, 6):
                failures.append(f"preflight returned {result} for unavailable metadata")
        except Exception as error:
            failures.append(f"preflight could not report unavailable metadata: {error}")

    run_error = None
    try:
        shutil.copyfile(root / case["missing_metadata_disk"], disk)
        try:
            await run_guest(args, state, disk, test, root / "manifest.pub", root / "report.key",
                            root / "wrap", root / "stage", case.get("board_serial"), "_a",
                            removable_disk=removable_disk)
        except Exception as error:
            run_error = error
        try:
            serial_log = (state / "serial.log").read_text(errors="replace")
            diagnostic = ("auxinstall: metadata provisioning disabled; "
                          "durable version floor unavailable")
            if diagnostic not in serial_log:
                failures.append("serial log lacks the unavailable durable floor diagnostic")
        except OSError as error:
            failures.append(f"could not read provisioning serial log: {error}")
        if removable_disk is not None:
            if hashlib.sha256(removable_disk.read_bytes()).digest() != removable_digest:
                failures.append("same-label removable metadata media was written")
        if run_error is not None:
            failures.append(f"guest run failed: {run_error}")
        if failures:
            for failure in failures:
                print(f"FAIL {label}: {failure}", flush=True)
            raise ValueError(f"{label}: " + "; ".join(failures))
        print("PASS missing metadata starts status service and rejects preflight" +
              (" with same-label removable media" if removable else ""), flush=True)
    finally:
        disk.unlink(missing_ok=True)
        if removable_disk is not None:
            removable_disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def metadata_cases(args, root, case, catalog):
    metadata_case = os.environ.get("AUXINSTALL_E2E_METADATA_CASE", "all")
    if metadata_case not in ("all", "missing", "removable"):
        raise ValueError(f"unknown metadata test case: {metadata_case}")
    metadata_failures = []
    if metadata_case in ("all", "missing"):
        try:
            await reject_missing_metadata(args, root, catalog, removable=False)
        except Exception as error:
            metadata_failures.append(str(error))
    if metadata_case in ("all", "removable"):
        try:
            await reject_missing_metadata(args, root, catalog, removable=True)
        except Exception as error:
            metadata_failures.append(str(error))
    if metadata_failures:
        raise ValueError("metadata e2e failed: " + "; ".join(metadata_failures))
async def refuse_oversize_target(args, root, case, catalog):
    state = Path(tempfile.mkdtemp(prefix="oversize-", dir=args.output))

    async def test(adb, reconnect):
        async with providing(adb, catalog):
            result = await adb.command("preflight", catalog.install_id, (2,))
            check(result == 2, f"oversize preflight result {result}")

    try:
        await run_guest(args, state, root / file_name(case["big_disk"]), test,
                        root / "manifest.pub", root / "report.key",
                        root / "wrap", root / "stage", case.get("board_serial"), "_a")
        print("PASS a target above the 128 MiB preflight cap is refused", flush=True)
    finally:
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def reject_incomplete_install(args, root, case, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="incomplete-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            result = await adb.command("install", catalog.install_id, (6,))
            check(result == 6, f"incomplete install result {result}")
            status = await adb.status(catalog.install_id)
            check(status["state"] == "interrupted" and status["result"] is None,
                  f"incomplete install state {status!r}")
            await adb.command("abort", catalog.install_id)
            final = await adb.status(catalog.install_id)
            check(final["state"] == "aborted", "abort did not clear the incomplete transaction")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
        print("PASS install without write and readback of every item is refused", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def reject_loose_control(args, root, case, seed):
    state = Path(tempfile.mkdtemp(prefix="control-", dir=args.output))
    disk = state / "disk.raw"
    malformed = (
        b'{"v":1,"op":"status"}garbage\n',
        b'{"v":1,"op":"status","op":"start"}\n',
        b'{"v":1,"op":"status","evil":1}\n',
        b'{"v":1,"op":"status","command":"install","manifest":"AUXINSTALL1.manifest"}\n',
    )

    async def test(adb, reconnect):
        async with adb.stream(CONTROL) as (reader, writer):
            writer.write(b'{"v":1,"op":"status"}\n')
            await writer.drain()
            line = await reader.readuntil(b"\n")
            msg = json.loads(line.decode())
            check(msg.get("ok") is True, "a valid status control request was refused")
        for request in malformed:
            async with asyncio.timeout(15), adb.stream(CONTROL) as (reader, writer):
                writer.write(request)
                await writer.drain()
                reply = await reader.read()
            check(reply == b'{"v":1,"ok":false,"error":22}\n',
                  f"malformed control request accepted: {request!r} -> {reply!r}")
        print("PASS loose control requests are refused", flush=True)

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def install_from_vdb(args, root, case, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="vdb-", dir=args.output))
    disk = state / "disk.raw"
    offsets, size, expected = (case[k] for k in ("offsets", "size", "sha256"))
    sys_offsets, sys_size, sys_expected = (
        case["system"][key] for key in ("offsets", "size", "sha256"))

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            await adb.command("install", catalog.install_id)
        final = await adb.status(catalog.install_id)
        check(final["state"] == "completed" and final["result"] == 0,
              f"install from /dev/vdb did not complete: {final!r}")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a", meta_first=True)
        check(digest_region(disk, offsets["b"], size) == expected,
              "the /dev/vdb target boot slot was not written as expected")
        check(digest_region(disk, sys_offsets["b"], sys_size) == sys_expected,
              "the /dev/vdb target system slot was not written as expected")
        print("PASS install resolves the target disk through the block registry", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def install_4k(args, root, case, catalog, seed, prefix="sector4k",
                     logical_block_size=4096,
                     description="4K logical-sector"):
    state = Path(tempfile.mkdtemp(prefix=prefix + "-", dir=args.output))
    disk = state / "disk.raw"
    offsets, size, expected = (case[k] for k in ("offsets", "size", "sha256"))
    sys_offsets, sys_size, sys_expected = (
        case["system"][key] for key in ("offsets", "size", "sha256"))

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            await adb.command("install", catalog.install_id)
        final = await adb.status(catalog.install_id)
        check(final["state"] == "completed" and final["result"] == 0,
              f"4K logical-sector install did not complete: {final!r}")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a",
                        logical_block_size=logical_block_size)
        check(digest_region(disk, offsets["b"], size) == expected,
              "the 4K target boot slot was not written as expected")
        check(digest_region(disk, sys_offsets["b"], sys_size) == sys_expected,
              "the 4K target system slot was not written as expected")
        print(f"PASS install resolves {description} GPT geometry", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def reject_floor_failure(args, root, case, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="floor-failure-", dir=args.output))
    disk = state / "disk.raw"

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            result = await adb.command("install", catalog.install_id, (3, 6))
        status = await adb.status(catalog.install_id)
        check(status["state"] == "interrupted" and status["result"] is None,
              f"unflushed floor marked transaction completed: {status!r}")
        check(result == 6, f"read-only floor install result {result}")
        print("PASS floor update precedes completed transaction state", flush=True)

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a", meta_readonly=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


async def install_plain_hash_tree(args, root, case, catalog, seed):
    state = Path(tempfile.mkdtemp(prefix="plain-", dir=args.output))
    disk = state / "disk.raw"
    offsets, size, expected = (case[k] for k in ("offsets", "size", "sha256"))
    sys_offsets, sys_size, sys_expected = (
        case["system"][key] for key in ("offsets", "size", "sha256"))

    async def test(adb, reconnect):
        adb.report = case.get("test_attestation")
        async with providing(adb, catalog):
            await adb.command("install", catalog.install_id)
        final = await adb.status(catalog.install_id)
        check(final["state"] == "completed" and final["result"] == 0,
              f"plain hash-tree install did not complete: {final!r}")

    try:
        shutil.copyfile(seed, disk)
        await run_guest(args, state, disk, test, root / "manifest.pub",
                        root / "report.key", root / "wrap", root / "stage",
                        case.get("board_serial"), "_a")
        check(digest_region(disk, offsets["b"], size) == expected,
              "the boot slot was not written as expected")
        check(digest_region(disk, sys_offsets["b"], sys_size) == sys_expected,
              "the plain hash-tree system slot was not written as expected")
        print("PASS plain hash-tree install and readback", flush=True)
    finally:
        disk.unlink(missing_ok=True)
        (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)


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
        for name in ("slot-a.manifest", "slot-b.manifest", "slot-a-newer.manifest",
                     "incomplete.manifest", "denied.manifest", "unknown.manifest",
                     "oversize.manifest", "metadata.manifest", "misc.manifest",
                     "cache.manifest", "super.manifest", "lun.manifest"):
            check((root / name).is_file(), f"bundle lacks {name}")
        catalog = Catalog(root, stack, root / "slot-a.manifest")
        catalog_b = Catalog(root, stack, root / "slot-b.manifest")
        newer = Catalog(root, stack, root / "slot-a-newer.manifest")
        denied = Catalog(root, stack, root / "denied.manifest")
        unknown = Catalog(root, stack, root / "unknown.manifest")
        metadata = Catalog(root, stack, root / "metadata.manifest")
        misc = Catalog(root, stack, root / "misc.manifest")
        cache = Catalog(root, stack, root / "cache.manifest")
        super_partition = Catalog(root, stack, root / "super.manifest")
        lun = Catalog(root, stack, root / "lun.manifest")
        oversize = Catalog(root, stack, root / "oversize.manifest", lazy={"huge.img"})
        incomplete = Catalog(root, stack, root / "incomplete.manifest")
        item = file_name(case["interrupt_file"])
        check(item in catalog.files and catalog.files[item][1] > CHUNK, "need a multi-chunk target")
        seed = root / file_name(case["disk"])
        check(seed.is_file(), "need a regular QEMU disk fixture")
        offsets, size, expected = (case[k] for k in ("offsets", "size", "sha256"))
        check(all(uint(offsets[slot]) for slot in "ab") and uint(size) and size > 0, "invalid readback range")
        before = {slot: digest_region(seed, offsets[slot], size) for slot in "ab"}
        check(expected not in before.values(), "a slot already contains the expected bytes")
        # The resume run boots from slot a and must fill b, the abort run boots from b and must only touch a.
        for abort in (False, True):
            running, target = ("b", "a") if abort else ("a", "b")
            state = Path(tempfile.mkdtemp(prefix="abort-" if abort else "resume-", dir=args.output))
            disk = state / "disk.raw"
            try:
                shutil.copyfile(seed, disk)

                    async def test(adb, reconnect, selected=selected,
                                   selected_newer=selected_newer, abort=abort):
                        adb.report = case.get("test_attestation")
                        await transaction(adb, selected, item, reconnect, abort, selected_newer)
                    await run_guest(args, state, disk, test, root / "manifest.pub",
                                    root / "report.key", root / "wrap", root / "stage",
                                    case.get("board_serial"), "_" + running)
                    after = {slot: digest_region(disk, offsets[slot], size) for slot in "ab"}
                    check(after[running] == before[running], f"the running slot {running} was written")
                    after_system = {slot: digest_region(disk, sys_offsets[slot], sys_size)
                                    for slot in "ab"}
                    check(after_system[running] == sys_before[running],
                          f"the running slot {running} system partition was written")
                    if abort:
                        check(after[target] not in (before[target], expected),
                              f"the aborted install did not stop in the middle of slot {target}")
                        check(after_system[target] == sys_before[target],
                              f"the aborted install touched system slot {target}")
                    else:
                        check(after[target] == expected, f"partition readback mismatch: {after[target]}")
                        print(f"PASS target readback slot={target} bytes={size} sha256={after[target]}", flush=True)
                        check(after_system[target] == sys_expected,
                              f"plain hash-tree readback mismatch: {after_system[target]}")
                        print(f"PASS plain hash-tree readback slot={target} bytes={sys_size} "
                              f"sha256={after_system[target]}", flush=True)
                finally:
                    disk.unlink(missing_ok=True)
                    (state / "adbd-tcp-initramfs.cpio").unlink(missing_ok=True)
        if flow in ("all", "tamper"):
            await refuse_tampered(args, root, case, catalog, item, seed)
        if flow in ("all", "other_slot"):
            await refuse_other_slot(args, root, case, catalog, seed)
        if flow in ("all", "serial"):
            await require_serial(args, root, catalog)
        if flow in ("all", "first_install"):
            await first_install(args, root, catalog, seed)
        if flow in ("all", "policy"):
            await refuse_partition_policy(args, root, case, seed,
                                          ((denied, "denied"), (unknown, "unknown")))
        if flow in ("all", "removed_targets"):
            await refuse_removed_targets(args, root, case, seed,
                                         ((metadata, "metadata"), (misc, "misc"),
                                          (cache, "cache"), (super_partition, "super")))
        if flow in ("all", "slot_token"):
            await refuse_slot_token(args, root, case, seed, (
                ("fooandroidboot.slot_suffix=_b", catalog_b, 5, "prefixed malformed token"),
                ("androidboot.slot_suffix=_ab", catalog, 5, "suffixed malformed token"),
                ("fooandroidboot.slot_suffix=_b androidboot.slot_suffix=_a",
                 catalog, 0, "valid token after malformed prefix"),
            ))
        if flow in ("all", "preflight_readonly"):
            await preflight_readonly(args, root, case, catalog, seed)
        if flow in ("all", "oversize"):
            await refuse_oversize_target(args, root, case, oversize)
        if flow in ("all", "incomplete"):
            await reject_incomplete_install(args, root, case, incomplete, seed)
        if flow in ("all", "control"):
            await reject_loose_control(args, root, case, seed)
        if flow in ("all", "stale_temp"):
            await install_with_stale_temp(args, root, case, catalog, seed)
        if flow in ("all", "meta_permissions"):
            await refuse_loose_metadata(args, root, case, catalog)
        if flow in ("all", "vdb"):
            await install_from_vdb(args, root, case, catalog, seed)
        if flow in ("all", "sector4k"):
            await install_4k(args, root, case, catalog, root / file_name(case["disk4k"]))
        if flow in ("all", "sector4k16"):
            await install_4k(args, root, case, catalog,
                             root / file_name(case["disk4k16"]),
                             prefix="sector4k16",
                             description="4K partition-16 logical-sector")
        if flow in ("all", "gpt_stride"):
            await install_4k(args, root, case, catalog,
                             root / file_name(case["stride_disk"]),
                             prefix="gpt-stride", logical_block_size=512,
                             description="nondefault GPT entry stride")
        if flow in ("all", "gpt_short"):
            await install_4k(args, root, case, catalog,
                             root / file_name(case["short_disk"]),
                             prefix="gpt-short", logical_block_size=512,
                             description="short GPT entry table")
        if flow in ("all", "lun"):
            await refuse_lun(args, root, case, lun, seed)
        if flow in ("all", "floor_failure"):
            await reject_floor_failure(args, root, case, catalog, seed)
        if flow in ("all", "plain_hash_tree"):
            await install_plain_hash_tree(args, root, case, catalog, seed)
        if flow in ("all", "missing_floor"):
            await reject_missing_floor_mount(args, root, catalog)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--bundle", type=Path)
    mode.add_argument("--wire", action="store_true")
    parser.add_argument("--flow", default="all", choices=(
        "all", "resume", "tamper", "other_slot", "serial", "first_install",
        "policy", "removed_targets", "slot_token", "preflight_readonly", "oversize",
        "incomplete", "control", "stale_temp", "meta_permissions", "vdb", "sector4k",
        "sector4k16", "gpt_stride", "gpt_short", "lun",
        "floor_failure",
        "plain_hash_tree", "missing_floor"))
    parser.add_argument("--launcher", type=Path, default=UTILS / "run-adbd-tcp-qemu.sh")
    args = parser.parse_args()
    args.build, args.output, args.launcher = (path.resolve() for path in (args.build, args.output, args.launcher))
    args.output.mkdir(parents=True, exist_ok=True)
    asyncio.run(main(args))
