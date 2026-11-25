#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require real EFI -> Linux VM execution and a surviving host shell."""
import argparse
import os
import re
import selectors
import subprocess
import time
import uuid


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--panic", action="store_true")
    parser.add_argument("--selftest", nargs="?", const="handoff", choices=("handoff", "ram"))
    parser.add_argument("--unsupported", action="store_true")
    parser.add_argument("--host-shell", action="store_true")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.unsupported and args.selftest != "handoff":
        parser.error("--unsupported requires the handoff selftest")
    test_label = b"EFI VM RAM" if args.selftest == "ram" else b"EFI VM"
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()
    state = "shell" if args.host_shell else "login"
    token = uuid.uuid4().hex
    cursor = 0

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

    try:
        deadline = time.monotonic() + args.timeout
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if b"PANIC:" in output:
                    raise RuntimeError("host panicked")
                segment = output[cursor:]
                if args.selftest:
                    if re.search(rb"FAIL:[^\r\n]+[\r\n]", output):
                        raise RuntimeError("EFI VM selftest failed")
                    match = re.search(test_label + rb" self test done: ([1-9][0-9]*) passed, 0 failed", output)
                    if match:
                        unsupported = b"EFI VM handoff unsupported: no owned EL2 engine" in output
                        if unsupported != args.unsupported:
                            raise RuntimeError("incorrect EFI VM support classification")
                        print("PASS: EFI VM selftest", match[1].decode(), "unsupported" if unsupported else "executed")
                        return
                    continue
                if state == "login" and b" login:" in segment:
                    send("root\n")
                    state = "shell"
                elif state == "shell" and re.search(rb"(?:^|\n)[^\r\n]*[$#] ", segment):
                    cursor = len(output)
                    send("efi create --pages 32768 --execution el1 --handoff vm --timeout 600000\n")
                    state = "runtime"
                elif state == "runtime":
                    match = re.search(rb"(?:^|\n)(\d+) generation=\d+ execution=el1 state=live .* handoff=vm", segment)
                    if match:
                        identifier = match[1].decode()
                        cursor = len(output)
                        send(f"efi run --runtime {identifier} /efi/Linux.efi "
                             "'initrd=\\linux-initramfs.cpio' earlycon=pl011,mmio32,0x9000000 "
                             "console=ttyAMA0 rdinit=/init nokaslr acpi=off panic=1 "
                             "usb_gadget_functions=adb\n")
                        state = "linux"
                elif state == "linux":
                    if b"EFI Linux shell ready" in segment:
                        cursor = len(output)
                        state = "guest-shell"
                    elif re.search(rb"EFI_STATUS=.* exit=", segment):
                        raise RuntimeError("EFI image returned before Linux shell")
                elif state == "guest-shell" and re.search(rb"(?:^|\n)[^\r\n]*# ", segment):
                    cursor = len(output)
                    send(f"printf 'GUEST-%s\\n' {token}; uname -s; "
                         "sleep 1; echo GUEST-TIMER-OK; cat /proc/interrupts; "
                         f"printf 'IRQ-%s\\n' {token}\n")
                    state = "command"
                elif state == "command" and re.search(rb"(?:^|\n)GUEST-" + token.encode() + rb"\r*\n", segment) and re.search(
                        rb"(?:^|\n)IRQ-" + token.encode() + rb"\r*\n", segment):
                    if not re.search(rb"(?:^|\n)Linux\r*\n", segment):
                        raise RuntimeError("guest command did not run under Linux")
                    for name in (b"arch_timer", b"uart-pl011"):
                        counts = re.findall(rb"(?:^|\n)\s*\d+:\s+(\d+)[^\n]*" + name, segment)
                        if not counts or not any(int(count) for count in counts):
                            raise RuntimeError("guest interrupt did not fire: " + name.decode())
                    cursor = len(output)
                    send("echo 1 > /proc/sys/kernel/sysrq; echo c > /proc/sysrq-trigger\n" if args.panic else "poweroff -f\n")
                    state = "return"
                elif state == "return":
                    match = re.search(rb"EFI_STATUS=0x([0-9a-f]+) valid=(\d+) exit=(-?\d+)\r*\n", segment)
                    if match:
                        status, valid, code = (int(match[1], 16), int(match[2]), int(match[3]))
                        if valid != 1 or (args.panic and (not status or code != 1)) or (
                                not args.panic and (status or code)):
                            raise RuntimeError("incorrect guest termination result")
                        if args.panic and b"Kernel panic" not in output:
                            raise RuntimeError("missing actual Linux panic")
                        cursor = len(output)
                        send(f"printf 'HOST-%s\\n' {token}; uname -s; echo HOST-SURVIVED\n")
                        state = "host"
                elif state == "host" and re.search(rb"(?:^|\n)HOST-" + token.encode() + rb"\r*\n", segment) and re.search(
                        rb"(?:^|\n)HOST-SURVIVED\r*\n", segment):
                    if b"AuxiliaryOS" not in segment:
                        raise RuntimeError("the post-guest shell is not the host")
                    print("PASS: EFI VM Linux shell, timer, termination and host shell")
                    return
                if process.poll() is not None:
                    raise RuntimeError("outer VM exited before host preservation proof")
            raise RuntimeError("EFI VM Linux acceptance timed out")
    finally:
        selector.close()
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    run()
