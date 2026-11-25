#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Drive an EFI VM and require a real WinPE command before host recovery."""

import argparse
import json
import os
from pathlib import Path
import re
import selectors
import subprocess
import time


STATUS = re.compile(
    rb"^Runtime (\d+) generation \d+: EFI_STATUS=0x([0-9a-f]+) valid=(\d+) exit=(-?\d+)\r*\n", re.MULTILINE,
)


def verify_exit(output, runtime, guest_observed):
    status = STATUS.search(output)
    if not status:
        return False
    if status[1] != runtime or int(status[2], 16) or status.group(3, 4) != (b"1", b"0"):
        raise RuntimeError("EFI VM did not return successfully")
    if not guest_observed:
        raise RuntimeError("missing fresh WinPE command after VM handoff")
    return True


def verify_probe(state, image):
    if state["bugcheck"] != ["0x0"] * 5:
        raise RuntimeError("WinPE bugchecked before the guest command could be verified")
    def pids(name):
        return [p["pid"] for p in state["processes"] if p["pid"] > 4 and p["name"].casefold() == name]
    shell, command = pids("winpeshl.exe"), pids(image)
    return len(shell) == len(command) == 1 and shell[0] != command[0]


def probe(socket, bounds, image, log):
    script = Path(__file__).resolve().with_name("vm-gdb.py")
    result = subprocess.run(
        ["gdb", "-nx", "-batch", "-ex", f"target remote {socket}", "-ex", f"source {script}"],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        env=dict(os.environ, EFI_VM_RAM_BOUNDS=json.dumps(bounds)), timeout=20,
    )
    log.write(result.stdout)
    if result.returncode:
        raise RuntimeError("could not read the owned QEMU guest with GDB")
    for line in result.stdout.splitlines():
        if line.startswith(b"EFI-VM-NT "):
            return verify_probe(json.loads(line.removeprefix(b"EFI-VM-NT ")), image)
    return False


def run(command, log_path, socket, token, timeout):
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    deadline = time.monotonic() + timeout
    output = bytearray()
    state = "login"
    runtime = None
    bounds = None
    next_probe = 0
    guest_observed = False
    image = f"p{token[:10].decode()}.exe"

    def send(text):
        process.stdin.write(text + b"\n")
        process.stdin.flush()
        output.clear()

    try:
        with selectors.DefaultSelector() as poll, open(log_path, "xb", buffering=0) as log, \
                Path(log_path).with_name("native.log").open("xb", buffering=0) as native:
            poll.register(process.stdout, selectors.EVENT_READ)
            while time.monotonic() < deadline:
                if poll.select(min(0.25, max(0, deadline - time.monotonic()))):
                    data = os.read(process.stdout.fileno(), 65536)
                    if not data:
                        raise RuntimeError(f"outer QEMU exited during {state}")
                    log.write(data)
                    output.extend(data)
                if len(output) > 8 * 1024 * 1024:
                    raise RuntimeError(f"unexpected serial output volume during {state}")
                if b"PANIC:" in output:
                    raise RuntimeError("host panicked")
                if state == "login" and b" login:" in output:
                    send(b"root")
                    state = "shell"
                elif state == "shell" and re.search(rb"(?:^|\n)[^\r\n]*# $", output):
                    send(b"efi create --handoff vm --execution el1 --boot-disk vda --pages 524288 --timeout 1800000")
                    state = "create"
                elif state == "create":
                    info = re.search(
                        rb"^([0-9]+) generation=[0-9]+ execution=el1 state=live pages=524288 "
                        rb"free=524288 physical=(0x[0-9a-f]+) handoff=vm\r*\n", output, re.MULTILINE,
                    )
                    if info:
                        runtime = info[1]
                        start = int(info[2], 16)
                        bounds = (start, start + (524288 << 12))
                        send(b"efi run --runtime " + runtime + b" 'fat://[block:kernel:vda1]/efi/boot/bootaa64.efi'")
                        state = "guest"
                    elif re.search(rb"(?:^|\n)[^\r\n]*# $", output):
                        raise RuntimeError("could not create the requested private VM")
                elif state == "guest":
                    if verify_exit(output, runtime, guest_observed):
                        send(b"printf 'EFI-VM-HOST-%s\\n' " + token + b"; uname -s")
                        state = "host"
                    elif not guest_observed and time.monotonic() >= next_probe and re.search(
                            rb"EFI VM Runtime " + runtime + rb" handed off to its EL1 vCPU\r*\n", output):
                        guest_observed = probe(socket, bounds, image, native)
                        next_probe = time.monotonic() + 5
                elif state == "host" and re.search(rb"(?:^|\n)EFI-VM-HOST-" + token + rb"\r*\nAuxiliaryOS\r*\n", output):
                    print("PASS: WinPE command ran in the EFI VM and the host recovered after guest shutdown")
                    return
        raise RuntimeError(f"timeout during {state}")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        process.stdin.close()
        process.stdout.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--token", required=True)
    parser.add_argument("--gdb-socket", required=True)
    parser.add_argument("--timeout", type=int, default=3600)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command or args.timeout <= 0 or not re.fullmatch(r"[0-9a-f]{32}", args.token):
        parser.error("expected a command, positive timeout and UUID hex token")
    run(command, args.log, args.gdb_socket, args.token.encode(), args.timeout)
