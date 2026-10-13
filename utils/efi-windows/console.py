#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Deliver the original Windows EFI boot command to an existing diagnostic VM."""

import argparse
import re
import selectors
import socket
import sys
import time


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uart", required=True, help="QEMU serial Unix socket")
    parser.add_argument("--log", required=True, help="Record the actual console dialogue")
    parser.add_argument("--observe-seconds", type=float, default=120)
    args = parser.parse_args()
    if args.observe_seconds <= 0:
        parser.error("observation interval must be positive")

    console = socket.socket(socket.AF_UNIX)
    console.connect(args.uart)
    console.setblocking(False)
    selector = selectors.DefaultSelector()
    selector.register(console, selectors.EVENT_READ)
    pending = bytearray()
    phase = "login"
    identifier = None
    deadline = time.monotonic() + args.observe_seconds

    def send(command):
        console.sendall(command.encode())
        pending.clear()

    try:
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(timeout=0.1):
                    data = key.fileobj.recv(65536)
                    if not data:
                        raise RuntimeError(f"serial connection closed during {phase}")
                    log.write(data)
                    pending.extend(data)
                if b"PANIC:" in pending or b"Unhandled CPU Exception" in pending:
                    raise RuntimeError(f"guest failed during {phase}; VM and evidence retained")
                if phase == "login" and b"kernel login:" in pending:
                    send("root\n")
                    phase = "shell"
                prompt = re.search(rb"(?:^|\n)[^\r\n]*\$ $", pending)
                if phase == "shell" and prompt:
                    send("efi create --pages 4096 --execution el0\n")
                    phase = "runtime"
                elif phase == "runtime" and prompt:
                    match = re.search(rb"(?:^|\n)(\d+) generation=\d+ execution=el0 state=live pages=4096 ", pending)
                    if not match:
                        raise RuntimeError("EFI Runtime creation did not report a live domain")
                    identifier = match[1].decode()
                    send("mkdir -p /mnt/windows\n")
                    phase = "directory"
                elif phase == "directory" and prompt:
                    send("mount -t vfat -o ro /dev/vd1 /mnt/windows\n")
                    phase = "mount"
                elif phase == "mount" and prompt:
                    if not re.search(rb"INFO: fs: mounted /dev/vd1 \(fat\) on /mnt/windows\r?\n", pending):
                        raise RuntimeError("the original Windows boot partition was not mounted")
                    command = f"efi run --runtime {identifier} /mnt/windows/efi/boot/bootaa64.efi"
                    send(command + "\n")
                    phase = "launch"
                elif phase == "launch" and (
                    re.search(rb"(?:^|\n)[^\r\n]*\$ " + re.escape(command.encode()) + rb"\r?\n", pending)
                    or f"EFI Runtime {identifier}: MMU configuration before ExitBootServices".encode() in pending
                ):
                    print(f"DELIVERED: original Windows EFI boot command to Runtime {identifier}")
                    print("EBS, Windows kernel and WinPE command-line acceptance remain to be observed.")
                    return 0
            print(f"INCOMPLETE: observation expired during {phase}; existing VM was left running", file=sys.stderr)
            return 2
    finally:
        selector.close()
        console.close()


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
