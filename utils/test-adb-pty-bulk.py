#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure large shell-v2 PTY output through the QEMU ADB transport."""

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import socket
import struct
import tempfile
import time

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "adb_forward", HERE / "test-adb-forward.py")
adb_forward = importlib.util.module_from_spec(spec)
spec.loader.exec_module(adb_forward)
Forward = adb_forward.Forward
Guest = adb_forward.Guest
Host = adb_forward.Host
Wait = adb_forward.Wait
CLSE = adb_forward.CLSE
OKAY = adb_forward.OKAY
WRTE = adb_forward.WRTE


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def counter_snapshot(guest):
    try:
        text = guest.command("busctl --json get /kernel/usb/gadget/adb Counters")
    except RuntimeError as error:
        return {"error": str(error)}
    for line in reversed(text.splitlines()):
        line = line.strip()
        if line.startswith("{"):
            try:
                value = json.loads(line)
            except json.JSONDecodeError:
                continue
            if isinstance(value, dict):
                return value
    return {"error": "ADB counter property returned no JSON"}


def wait_for_netd(guest):
    def status_text():
        return guest.command("esysctl status netd")

    def status_name(output):
        for line in output.splitlines():
            fields = line.strip().split()
            if len(fields) >= 2 and fields[0] == "status:":
                return fields[1]
        return "unknown"

    status = status_text()
    state = status_name(status)
    print(json.dumps({"netd_initial_status": state}, sort_keys=True),
          flush=True)
    if state in ("stopped", "unknown"):
        guest.command("esysctl start netd")

    wait = Wait("netd unit reaches running", timeout=30)
    for _ in wait.poll(lambda: {"status": state}):
        status = status_text()
        state = status_name(status)
        if state == "running":
            print(json.dumps({"netd_status": state}, sort_keys=True),
                  flush=True)
            return
        time.sleep(0.2)
    wait.fail({"status": state, "output": status})


def drain_shell(forward, wait):
    received = 0
    frames = 0
    stderr = 0
    exit_status = None
    digest = hashlib.sha256()
    shell_stream = bytearray()
    started = time.monotonic()
    while True:
        command, arg0, arg1, payload = forward.receive(wait)
        if command == WRTE:
            forward.ack(command, arg0, arg1, wait)
            frames += 1
            shell_stream.extend(payload)
            while len(shell_stream) >= 5:
                channel = shell_stream[0]
                length = struct.unpack_from("<I", shell_stream, 1)[0]
                if len(shell_stream) < 5 + length:
                    break
                data = bytes(shell_stream[5:5 + length])
                del shell_stream[:5 + length]
                if channel == 1:
                    digest.update(data)
                    received += len(data)
                elif channel == 2:
                    stderr += len(data)
                elif channel == 3:
                    if len(data) != 1:
                        raise AssertionError(
                            f"invalid shell-v2 exit payload: {data!r}")
                    exit_status = data[0]
                else:
                    raise AssertionError(
                        f"unexpected shell-v2 channel {channel}")
            continue
        if command == CLSE:
            forward.send(CLSE, forward.local, forward.device, wait=wait)
            break
        raise AssertionError(f"unexpected ADB command 0x{command:08x}")
    if shell_stream:
        raise AssertionError(f"truncated shell-v2 stream: {len(shell_stream)} bytes")
    elapsed = time.monotonic() - started
    return {
        "bytes": received,
        "frames": frames,
        "stderr_bytes": stderr,
        "exit": exit_status,
        "seconds": elapsed,
        "rate_mib_s": received / elapsed / (1024 * 1024) if elapsed else 0,
        "sha256": digest.hexdigest(),
    }


def raw_shell_duplex(forward, wait):
    """Service raw stdin between output WRTEs for a 4 KiB peer."""
    forward.open("shell,v2,raw:head -c 4096 /dev/zero; read value; printf R")
    command, arg0, arg1, payload = forward.receive(wait)
    assert command == WRTE, command
    assert (arg0, arg1) == (forward.device, forward.local), (arg0, arg1)
    assert len(payload) <= 4096, len(payload)
    output = bytearray()
    shell_stream = bytearray()
    exit_status = None

    def consume(data):
        nonlocal exit_status
        shell_stream.extend(data)
        while len(shell_stream) >= 5:
            channel = shell_stream[0]
            length = struct.unpack_from("<I", shell_stream, 1)[0]
            if len(shell_stream) < 5 + length:
                return
            part = shell_stream[5:5 + length]
            del shell_stream[:5 + length]
            if channel == 1:
                output.extend(part)
            elif channel == 3:
                assert len(part) == 1
                exit_status = part[0]
            else:
                raise AssertionError(f"unexpected raw channel {channel}")

    stdin = b"\0" + struct.pack("<I", 2) + b"x\n"
    forward.send(WRTE, forward.device, forward.local, stdin, wait=wait)
    forward.ack(WRTE, arg0, arg1, wait)
    consume(payload)
    input_ack = False
    pending_output = []
    progress_wait = Wait("raw shell stdin ACK before next output ACK",
                         timeout=min(wait.limit, 5))
    while True:
        command, arg0, arg1, payload = forward.receive(progress_wait)
        if command == OKAY:
            if arg0 == forward.device and arg1 == forward.local:
                input_ack = True
                break
            raise AssertionError(f"unexpected raw shell OKAY {(arg0, arg1)}")
        if command == WRTE:
            assert (arg0, arg1) == (forward.device, forward.local), (arg0, arg1)
            pending_output.append((command, arg0, arg1, payload))
            continue
        if command == CLSE:
            raise AssertionError("raw shell closed before consuming stdin")
        raise AssertionError(f"unexpected raw ADB command 0x{command:08x}")
    assert input_ack, "raw shell input was not acknowledged"

    for command, arg0, arg1, payload in pending_output:
        forward.ack(command, arg0, arg1, wait)
        consume(payload)
    while True:
        command, arg0, arg1, payload = forward.receive(wait)
        if command == WRTE:
            forward.ack(command, arg0, arg1, wait)
            consume(payload)
            continue
        if command == CLSE:
            forward.send(CLSE, forward.local, forward.device, wait=wait)
            break
        raise AssertionError(f"unexpected raw ADB command 0x{command:08x}")
    assert not shell_stream, f"truncated raw shell-v2 stream: {len(shell_stream)}"
    assert len(output) == 4097 and output[-1:] == b"R", len(output)
    assert exit_status == 0, exit_status


def run(args):
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="adb-pty-bulk-", dir=build))
    port = free_port()
    extra = ("-nic", "none", "-netdev",
             f"user,id=adb,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=adb")
    guest = Guest.__new__(Guest)
    forward = None
    try:
        guest.__init__(build, output, qemu_args=extra,
                       cmdline="loglevel=6 usb_gadget_functions=adb",
                       initrd="test-initramfs.cpio")
        cmdline = guest.command("cat /proc/cmdline").split()
        assert [word for word in cmdline
                if word.startswith("usb_gadget_functions=")] == [
                    "usb_gadget_functions=adb"]
        wait_for_netd(guest)
        guest.command("/bin/busctl --timeout 300000 wait "
                      "/system/network Snapshot")
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        host = Host(output, "pty-host")
        key = host.public.decode()
        guest.command("mkdir -p /etc/adb; : >/etc/adb/adb_keys")
        for offset in range(0, len(key), 64):
            chunk = shlex.quote(key[offset:offset + 64])
            guest.command(f"printf '%s' {chunk} >>/etc/adb/adb_keys")
        guest.command("printf '\\n' >>/etc/adb/adb_keys; chmod 600 /etc/adb/adb_keys")
        before = counter_snapshot(guest)
        forward = Forward(host, port, guest)
        command = f"head -c {args.bytes} /dev/zero"
        forward.open("shell,v2,pty:" + command)
        result = drain_shell(forward, Wait("ADB PTY bulk output", args.timeout))
        after = counter_snapshot(guest)
        result.update({"command": command, "before": before, "after": after,
                       "bytes_requested": args.bytes})
        print(json.dumps(result, sort_keys=True), flush=True)
        assert result["bytes"] == args.bytes, result
        assert result["exit"] == 0, result
        assert result["rate_mib_s"] >= args.min_rate and \
            result["frames"] <= args.max_frames, result
        forward.stream.close()
        forward = None
        forward = Forward(host, port, guest)
        raw_shell_duplex(forward, Wait("ADB raw shell duplex", args.timeout))
        print(json.dumps({"raw_shell_duplex": "pass"}, sort_keys=True), flush=True)
    finally:
        if forward is not None:
            forward.stream.close()
        guest.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path,
                        default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--bytes", type=int, default=8 * 1024 * 1024)
    parser.add_argument("--timeout", type=float, default=30)
    parser.add_argument("--min-rate", type=float, default=0.5)
    parser.add_argument("--max-frames", type=int, default=4096)
    args = parser.parse_args()
    if (args.bytes <= 0 or args.timeout <= 0 or args.min_rate <= 0 or
            args.max_frames <= 0):
        parser.error("--bytes, --timeout, --min-rate and --max-frames "
                     "must be positive")
    run(args)


if __name__ == "__main__":
    main()
