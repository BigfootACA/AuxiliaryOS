#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Inject real UART bytes at console-redirection checkpoints on the second port."""

import argparse
import os
import socket
import sys
import time


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--main-log", required=True)
    parser.add_argument("--uart-log", required=True)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--pid", type=int, required=True)
    args = parser.parse_args()
    checkpoints = (
        (0, b"EFI console redirect input ready", b"redir\r"),
        (0, b"REDIR-APP READY", b"echo42\r"),
    )
    deadline = time.monotonic() + 160
    paths = [args.main_log, args.uart_log]
    logs = []
    for path in paths:
        try:
            logs.append(open(path, "rb", buffering=0))
        except FileNotFoundError:
            logs.append(None)
    accumulated = [b"", b""]
    connection = None
    checkpoint = 0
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
            for index in range(len(paths)):
                if logs[index] is None:
                    try:
                        logs[index] = open(paths[index], "rb", buffering=0)
                    except FileNotFoundError:
                        continue
                accumulated[index] += logs[index].read(65536)
            if b"PANIC:" in accumulated[0] or b"FAIL:" in accumulated[0]:
                raise RuntimeError("the VM reported a redirection failure or kernel panic")
            if b"REDIR-APP FAIL" in accumulated[1]:
                raise RuntimeError("the redirection fixture reported a failure")
            while checkpoint < len(checkpoints):
                source, gate, payload = checkpoints[checkpoint]
                if gate not in accumulated[source]:
                    break
                if connection is None:
                    break
                connection.sendall(payload)
                print(f"PASS: {gate.decode()} ({len(payload)} UART bytes)", flush=True)
                checkpoint += 1
            if checkpoint == len(checkpoints):
                return 0
            try:
                os.kill(args.pid, 0)
            except ProcessLookupError:
                for index in range(len(paths)):
                    if logs[index] is not None:
                        final = logs[index].read(65536)
                        if final:
                            accumulated[index] += final
                while checkpoint < len(checkpoints):
                    source, gate, payload = checkpoints[checkpoint]
                    if gate not in accumulated[source] or connection is None:
                        break
                    connection.sendall(payload)
                    print(f"PASS: {gate.decode()} ({len(payload)} UART bytes)", flush=True)
                    checkpoint += 1
                if checkpoint == len(checkpoints):
                    return 0
                raise RuntimeError(f"VM exited before {checkpoints[checkpoint][1].decode()}")
            time.sleep(0.01)
        raise RuntimeError(f"timed out waiting for {checkpoints[checkpoint][1].decode()}")
    finally:
        if connection is not None:
            connection.close()
        for log in logs:
            if log is not None:
                log.close()


if __name__ == "__main__":
    try:
        sys.exit(run())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: EFI console redirect input: {error}", file=sys.stderr)
        sys.exit(1)
