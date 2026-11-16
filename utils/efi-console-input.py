#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Inject real UART bytes at native EFI console and SerialIo checkpoints."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import socket
import sys
import time
from efi_input_qmp import EfiInputQmp


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--qmp", required=True)
    parser.add_argument("--display-only", action="store_true")
    parser.add_argument("--form-browser-only", action="store_true")
    args = parser.parse_args()
    physical_checkpoints = (
        (b"EFI console input ready", b"a"),
        (b"EFI console first key received", b"\x1b[A\t\xc3\xa9\r"),
        (b"EFI console notify ready", b"b"),
        (b"EFI console reset ready", b"z"),
        (b"EFI console service probe passed", b""),
        (b"EFI serial input ready", b"\x00\x0d\x0a\xc3\xa9"),
        (b"EFI serial partial ready", b"xy"),
        (b"EFI serial reset ready", b"z"),
        (b"EFI serial service probe passed", b""),
        (b"EFI keyboard input ready", None),
        (b"EFI keyboard notify ready", None),
        (b"EFI keyboard modifier input ready", None),
        (b"EFI relative input ready", None),
        (b"EFI absolute input ready", None),
        (b"EFI standard keyboard input ready", None),
        (b"EFI physical input service probe passed", b""),
        (b"EFI GOP scanout ready", None),
        (b"EFI GOP framebuffer service probe passed", b""),
    )
    form_browser_checkpoints = (
        (b"EFI FormBrowser2 edit ready", None),
        (b"EFI FormBrowser2 defaults ready", None),
        (b"EFI FormBrowser2 cancel ready", None),
    )
    if args.form_browser_only:
        checkpoints = form_browser_checkpoints
    elif args.display_only:
        checkpoints = physical_checkpoints[-2:]
    else:
        checkpoints = physical_checkpoints + form_browser_checkpoints
    deadline = time.monotonic() + 170
    connection = None
    log = None
    accumulated = b""
    checkpoint = 0
    qmp = EfiInputQmp(args.qmp)
    commands = ThreadPoolExecutor(max_workers=1)
    pending_input = None
    try:
        while time.monotonic() < deadline:
            if connection is None:
                candidate = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                candidate.settimeout(0.01)
                try:
                    candidate.connect(args.socket)
                except (FileNotFoundError, ConnectionRefusedError):
                    candidate.close()
                else:
                    connection = candidate
            if connection is not None:
                while True:
                    try:
                        received = connection.recv(65536)
                    except socket.timeout:
                        break
                    if not received:
                        break
            if log is None:
                try:
                    log = open(args.log, "rb", buffering=0)
                except FileNotFoundError:
                    pass
            if log is not None:
                accumulated += log.read(65536)
            failed = b"EFI console service probe failed" in accumulated or b"EFI serial probe failed" in accumulated
            failed |= b"EFI physical input probe failed" in accumulated
            failed |= b"EFI GOP probe failed" in accumulated
            if failed or b"PANIC:" in accumulated:
                raise RuntimeError("the VM reported a console failure or kernel panic")
            while checkpoint < len(checkpoints) and checkpoints[checkpoint][0] in accumulated:
                gate, payload = checkpoints[checkpoint]
                if payload is None:
                    if pending_input is None:
                        pending_input = commands.submit(qmp.inject, gate)
                    if not pending_input.done():
                        break
                    pending_input.result()
                    pending_input = None
                elif payload:
                    if connection is None:
                        break
                    connection.sendall(payload)
                source = "acknowledged QMP input" if payload is None else f"{len(payload)} UART bytes"
                print(f"PASS: {gate.decode()} ({source})", flush=True)
                checkpoint += 1
            if checkpoint == len(checkpoints):
                if not args.display_only and not args.form_browser_only and accumulated.count(b"EFI serial raw output\r\n") != 1:
                    raise RuntimeError("physical SerialIo output did not preserve a single raw CR/LF pair")
                return 0
            try:
                os.kill(args.pid, 0)
            except ProcessLookupError:
                # Consume the VM's final log write before declaring a missing gate.
                if log is not None:
                    final = log.read(65536)
                    if final:
                        accumulated += final
                        continue
                raise RuntimeError(f"VM exited before {checkpoints[checkpoint][0].decode()}")
            time.sleep(0.01)
        raise RuntimeError(f"timed out waiting for {checkpoints[checkpoint][0].decode()}")
    finally:
        commands.shutdown(wait=True, cancel_futures=True)
        qmp.close()
        if connection is not None:
            connection.close()
        if log is not None:
            log.close()


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: EFI UART input: {error}", file=sys.stderr)
        sys.exit(1)
