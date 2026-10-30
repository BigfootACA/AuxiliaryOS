#!/usr/bin/env python3
"""Run one firmware boot and wait for an exact success or failure marker."""

import json
from pathlib import Path
import socket
import subprocess
import sys
import time


def qmp_connect(path, process):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited {process.returncode}")
        connection = socket.socket(socket.AF_UNIX)
        try:
            connection.connect(str(path))
            stream = connection.makefile("rwb", buffering=0)
            stream.readline()
            stream.write(b'{"execute":"qmp_capabilities"}\n')
            while True:
                response = json.loads(stream.readline())
                if "return" in response or "error" in response:
                    return stream
        except (FileNotFoundError, ConnectionRefusedError):
            connection.close()
            time.sleep(0.05)
    raise RuntimeError("timeout connecting to QMP")


def main():
    success = sys.argv[2].encode()
    failure = sys.argv[3].encode()
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    log_path = out / "chardev.log"
    log_path.write_bytes(b"")
    qmp_path = out / "qmp.sock"
    try:
        qmp_path.unlink()
    except FileNotFoundError:
        pass
    process = subprocess.Popen(sys.argv[4:])
    qmp = qmp_connect(qmp_path, process)
    result = None
    deadline = time.monotonic() + 180
    try:
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise RuntimeError(f"QEMU exited {process.returncode}")
            data = log_path.read_bytes()
            if failure in data:
                result = "failure"
                break
            if success in data:
                result = "success"
                break
            time.sleep(0.05)
        if result is None:
            raise RuntimeError("timeout waiting for boot marker")
    finally:
        if process.poll() is None:
            qmp.write(b'{"execute":"quit"}\n')
        process.wait(timeout=10)
    print(f"{result}: {sys.argv[2]}")
    if result != "success":
        tail = log_path.read_bytes()[-4000:].decode(errors="replace")
        print(tail, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise
