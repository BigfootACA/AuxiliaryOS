#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Boot the QEMU ADB fixture and exercise it with the host adb client."""

import argparse
from contextlib import contextmanager
from pathlib import Path
import os
import socket
import subprocess
import tempfile
import time


UTILS = Path(__file__).resolve().parent
SIZE = 1024 * 1024


@contextmanager
def process(command, output, env, cwd):
    with output.open("wb") as log, subprocess.Popen(
            command, cwd=cwd, env=env, stdin=subprocess.DEVNULL,
            stdout=log, stderr=subprocess.STDOUT) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()


def smoke(build, output):
    with tempfile.TemporaryDirectory(prefix="guest-", dir=output) as workdir:
        check_guest(build, output, Path(workdir))


def check_guest(build, output, state):
    adb = os.environ.get("ADB", "adb")
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    serial = f"127.0.0.1:{port}"

    # Keep the test server and its client separate from the user's adb server.
    socket_name = "localfilesystem:adb.sock"
    key = state / "adbkey"
    env = dict(os.environ, O=str(build), ADBD_TCP_STATE=str(state),
               ADB_KEYS="", ADB_VENDOR_KEYS=str(key),
               ANDROID_USER_HOME=str(state), ADB_MDNS_AUTO_CONNECT="0",
               ADB_SERVER_SOCKET=socket_name)

    def client(*args, timeout=60, **kwargs):
        return subprocess.run([adb, *args], env=env, cwd=state,
                              stdin=subprocess.DEVNULL, capture_output=True,
                              timeout=timeout, **kwargs)

    def device(*args, **kwargs):
        return client("-s", serial, *args, **kwargs)

    subprocess.run([adb, "keygen", str(key)], env=env, cwd=state,
                   check=True, timeout=15)
    launch = [UTILS / "run-adbd-tcp-qemu.sh", "--no-build", "--port", str(port)]
    start_adb = [adb, "--one-device", serial, "-L", socket_name, "server", "nodaemon"]
    with (
        process(launch, output / "serial.log", env, state) as guest,
        process(start_adb, output / "adb-server.log", env, state) as server,
    ):
        deadline = time.monotonic() + 90
        result = None
        while time.monotonic() < deadline:
            if guest.poll() is not None or server.poll() is not None:
                raise RuntimeError("QEMU or the private adb server exited")
            if (state / "adb.sock").is_socket():
                # The forward exists before the guest has a DHCP address.
                try:
                    client("connect", serial, timeout=10)
                    result = device("get-state", timeout=10)
                    if result.stdout.strip() == b"device":
                        break
                except subprocess.TimeoutExpired as error:
                    result = error
            time.sleep(0.5)
        else:
            raise TimeoutError(f"{serial} did not become an ADB device: {result}")

        print(f"PASS adb connect {serial}", flush=True)
        features = device("features", check=True).stdout.splitlines()
        assert b"shell_v2" in features, features
        cmdline = device("shell", "cat /proc/cmdline", check=True).stdout.split()
        assert b"adb_tcp_port=5555" in cmdline, cmdline
        assert b"adb_tcp_interface=eth0" in cmdline, cmdline
        gadget_args = [arg for arg in cmdline if arg.startswith(b"usb_gadget_functions=")]
        assert gadget_args == [b"usb_gadget_functions=adb"], cmdline
        result = device("shell", "echo ok; exit 37")
        assert (result.returncode, result.stdout) == (37, b"ok\n"), result
        print("PASS shell_v2 output and exit status", flush=True)

        result = device("exec-out", "printf exec-ok", check=True)
        assert result.stdout == b"exec-ok", result
        print("PASS exec: output", flush=True)

        payload = os.urandom(SIZE)
        source, pulled = state / "source.bin", state / "pulled.bin"
        source.write_bytes(payload)
        remote = "/tmp/adbd-tcp.bin"
        device("push", str(source), remote, check=True)
        device("pull", remote, str(pulled), check=True)
        assert pulled.read_bytes() == payload, "sync: pulled bytes differ"
        print(f"PASS sync: push/pull {SIZE} bytes", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    try:
        smoke(args.build.resolve(), output)
    except subprocess.CalledProcessError as error:
        raise SystemExit(f"{error}\n{error.stderr!r}") from error


if __name__ == "__main__":
    main()
