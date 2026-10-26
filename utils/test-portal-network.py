#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check TCP restart/retry and IPv4 configuration using the real services."""
import argparse
import importlib.util
import os
from pathlib import Path
import socket
import tempfile
import time

spec = importlib.util.spec_from_file_location("portal", Path(__file__).with_name("test-portal-desktop.py"))
portal = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portal)


def tcp_states(guest, port):
    result = []
    for line in guest.command("cat /proc/net/tcp").splitlines():
        fields = line.split()
        if len(fields) > 3 and fields[1].endswith(f":{port:04X}"):
            result.append(fields[3])
    return result


def broadcast(guest):
    guest.command("ifconfig eth0 10.77.0.2 netmask 255.255.255.0 up")
    assert "broadcast 10.77.0.255" in guest.command("ifconfig eth0")
    guest.command("ifconfig eth0 netmask 255.255.0.0")
    assert "broadcast 10.77.255.255" in guest.command("ifconfig eth0")
    guest.command("ifconfig eth0 broadcast 10.77.1.250")
    guest.command("ifconfig eth0 netmask 255.0.0.0")
    assert "broadcast 10.77.1.250" in guest.command("ifconfig eth0")
    guest.command("ifconfig eth0 10.78.0.3")
    changed = guest.command("ifconfig eth0")
    assert "netmask 255.0.0.0 broadcast 10.255.255.255" in changed, changed
    guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 broadcast 10.0.2.255 up")
    print("PASS ifconfig: address plus mask, mask-only update and custom broadcast preservation", flush=True)


def restart(guest, output, port):
    host = portal.Host(output, "restart-host")
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "unknown host did not ask")
    guest.tcp("TcpStop")
    assert stream.recv(1) == b""
    guest.until(lambda: "05" in tcp_states(guest, 5555), "server did not enter FIN_WAIT2")
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    assert "05" in tcp_states(guest, 5555), "FIN_WAIT2 expired before the bind check"
    stream.close()
    guest.until(lambda: "06" in tcp_states(guest, 5555), "server did not enter TIME_WAIT")
    guest.tcp("TcpStop")
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    assert "06" in tcp_states(guest, 5555), "TIME_WAIT expired before the bind check"
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "restarted listener did not authenticate a fresh connection")
    guest.tcp("TcpStop")
    stream.close()
    print("PASS ADB listener reopens during verified FIN_WAIT2 and TIME_WAIT", flush=True)


def retry(guest):
    for stop in (False, True):
        guest.command("nc -l -p 5556 >/var/portal-listener 2>&1 &")
        guest.until(lambda: "0A" in tcp_states(guest, 5556), "competing listener missing")
        processes = guest.command("pidof nc")
        pid = next(int(line.strip()) for line in processes.splitlines() if line.strip().isdigit())
        generation = guest.call("/kernel/adb", "TcpStart", {"interface": "eth0", "port": 5556})["generation"]

        def conflicted():
            state = guest.get("/kernel/adb", "Tcp")
            return state if state["generation"] == generation and state["error"] == 98 else None

        state = guest.until(conflicted, "an occupied port did not report EADDRINUSE")
        assert state["enabled"] and not state["listening"]
        if stop:
            guest.tcp("TcpStop")
        guest.command(f"kill {pid}")
        if stop:
            time.sleep(1.5)
            state = guest.get("/kernel/adb", "Tcp")
            assert not state["enabled"] and not state["listening"], state
        else:
            state = guest.until(lambda: (s if (s := guest.get("/kernel/adb", "Tcp"))["listening"] else None),
                                "listener did not retry after the port was freed", timeout=5)
            assert state["generation"] == generation and state["error"] == 0, state
            guest.tcp("TcpStop")
    print("PASS listen conflict is preserved, recovery retries automatically, stop cancels retries", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="portal-network-", dir=build))
    print("logs:", output, flush=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=portal,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=portal")
    guest = portal.Guest.__new__(portal.Guest)
    try:
        guest.__init__(build, output, qemu_args=extra)
        guest.desktop()
        broadcast(guest)
        restart(guest, output, port)
        retry(guest)
        print("portal network: all checks passed", flush=True)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
