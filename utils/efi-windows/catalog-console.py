#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run an original optical EFI entry in an existing VM and retain failed guests."""

import argparse
import json
from pathlib import Path
import re
import socket
import sys
import time


def qmp(directory, command, arguments=None):
    with socket.socket(socket.AF_UNIX) as connection:
        connection.settimeout(5)
        connection.connect(str(directory / "qmp.sock"))
        with connection.makefile("rb") as stream:
            json.loads(stream.readline())
            for name, values in (("qmp_capabilities", {}), (command, arguments or {})):
                request = {"execute": name, "arguments": values}
                connection.sendall(json.dumps(request).encode() + b"\n")
                while True:
                    response = json.loads(stream.readline())
                    if "error" in response:
                        raise RuntimeError(response["error"])
                    if "return" in response:
                        break
            return response["return"]


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Existing VM's UART and QMP socket directory")
    parser.add_argument("--log", type=Path, help="Write this attempt to a new log file while preserving earlier attempts")
    parser.add_argument("--resume-shell", action="store_true", help="Start at an already logged-in shell")
    parser.add_argument("--runtime", type=int, help="Reuse this live Runtime instead of creating one")
    parser.add_argument("--execution", choices=("el0", "el1"), default="el0")
    parser.add_argument("--boot-path", default="fat://[block:kernel:sr01]/efi/boot/bootaa64.efi")
    parser.add_argument("--stop-desktop", action="store_true", help="Reduce desktop memory fragmentation for legacy CDboot")
    parser.add_argument("--observe-seconds", type=float, default=1200)
    parser.add_argument("--boot-key-delay", type=float, default=1, help="Continuous running seconds before pressing Return")
    parser.add_argument("--no-boot-key", action="store_true", help="Run an EFI program without sending a boot-selection key")
    args = parser.parse_args()
    if args.observe_seconds <= 0 or args.boot_key_delay <= 0:
        parser.error("observation interval and boot key delay must be positive")
    if args.runtime is not None and args.runtime <= 0:
        parser.error("Runtime identifier must be positive")
    if any(character in args.boot_path for character in "\r\n'\x00"):
        parser.error("boot path contains an unsupported command delimiter")

    directory = args.directory.resolve()
    pending = bytearray()
    phase = "shell" if args.resume_shell else "login"
    deadline = time.monotonic() + args.observe_seconds
    running_since = None
    pressed = False

    with socket.socket(socket.AF_UNIX) as uart:
        uart.connect(str(directory / "uart.sock"))
        uart.settimeout(0.1)
        if args.resume_shell:
            uart.sendall(b"\x15\n")

        def send(command):
            uart.sendall(command.encode() + b"\n")
            pending.clear()

        def launch(identifier):
            send(f"efi run --runtime {identifier} '{args.boot_path}'")
            print(f"DELIVERED: original optical EFI command to Runtime {identifier}", flush=True)

        log_path = args.log if args.log is not None else directory / "catalog-console.log"
        with log_path.open("xb", buffering=0) as log:
            while time.monotonic() < deadline:
                try:
                    data = uart.recv(65536)
                except socket.timeout:
                    data = None
                if data == b"":
                    raise RuntimeError("UART closed; same VM retained")
                if data:
                    log.write(data)
                    pending.extend(data)
                if b"PANIC:" in pending or b"Unhandled CPU Exception" in pending:
                    raise RuntimeError("guest fault; same VM retained")
                if phase == "login" and b"kernel login:" in pending:
                    send("root")
                    phase = "shell"
                prompt = re.search(rb"(?:^|\n)[^\r\n]*\$ (?=\[|\r|\n|$)", pending)
                if phase == "shell" and prompt:
                    if args.stop_desktop:
                        send("killall -STOP desktop-session; killall -TERM window-manager notificationd assistive desktop-shell; sleep 1")
                        phase = "desktop"
                    else:
                        phase = "prepare"
                elif phase == "desktop" and prompt:
                    phase = "prepare"
                if phase == "prepare":
                    if args.runtime is None:
                        send(f"efi create --pages 4096 --execution {args.execution}")
                        phase = "runtime"
                    else:
                        launch(args.runtime)
                        phase = "boot"
                elif phase == "runtime":
                    pattern = rb"(?:^|\n)(\d+) generation=\d+ execution=" + args.execution.encode() + rb" state=live pages=4096 "
                    match = re.search(pattern, pending)
                    if match:
                        launch(int(match[1]))
                        phase = "boot"
                    elif prompt and re.search(rb"(?:^|\n)(?:efi: create:|\d+ generation=)", pending):
                        if args.stop_desktop:
                            send("killall -CONT desktop-session")
                        raise RuntimeError("requested EFI execution mode was not created; same VM retained")
                if phase != "boot":
                    continue
                rejected = re.search(rb"(?:^|\n)efi: run: ([^\r\n]+)\r?\n", pending)
                if rejected and prompt:
                    reason = rejected[1].decode(errors="replace")
                    if args.stop_desktop:
                        send("killall -CONT desktop-session")
                    raise RuntimeError("EFI launch failed: " + reason + "; same VM retained")
                returned = re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=0x([0-9a-f]+) valid=([01]) exit=-?\d+\r?\n", pending)
                if returned:
                    status = int(returned[1], 16)
                    valid = returned[2] == b"1"
                    print("RETURNED: " + returned[0].decode().strip(), flush=True)
                    if args.stop_desktop:
                        send("killall -CONT desktop-session")
                    return 0 if valid and status == 0 else 1
                if not pressed and not args.no_boot_key:
                    running = qmp(directory, "query-status")["running"]
                    now = time.monotonic()
                    if not running:
                        running_since = None
                    elif running_since is None:
                        running_since = now
                    elif now - running_since >= args.boot_key_delay:
                        qmp(directory, "send-key", {"keys": [{"type": "qcode", "data": "ret"}], "hold-time": 100})
                        pressed = True
                        print("SENT: Return after a continuous running interval", flush=True)
    print("OBSERVATION ENDED: same VM retained: " + str(qmp(directory, "query-status")), flush=True)
    return 2


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
