#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Elapsed authorization timeout and operator access on the real portal."""
import argparse
import errno
import importlib.util
import json
import os
from pathlib import Path
import socket
import shlex
import tempfile
import time

spec = importlib.util.spec_from_file_location("portal", Path(__file__).with_name("test-portal-desktop.py"))
portal = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portal)


def operator(guest, output, port):
    guest.desktop()
    guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
    guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
    host = portal.Host(output, "operator-host")
    for choice in (0, 1):
        stream, trusted = host.connect(port)
        assert not trusted
        question = guest.until(lambda: guest.call("/system/portal", "TestInspect"), "operator cannot see question")[0]
        request = question["request"]
        assert request["title"] == "Allow network debugging?" and request["choices"] == ["Deny", "Allow"]
        assert host.fingerprint.replace(":", "") in request["body"].replace(":", "")
        guest.call("/system/portal", "TestAnswer", {"id": question["id"], "choice": choice})
        if choice:
            assert host.receive(stream)[0] == portal.CNXN
            host.shell(stream)
        else:
            host.unauthorized(stream)
        assert not guest.call("/system/portal", "List")
        stale = guest.command("busctl call /system/portal TestAnswer " +
                              shlex.quote(json.dumps({"id": question["id"], "choice": 1})) + " || true")
        assert "Stale" in stale or "stale" in stale, stale
        stream.close()
    print("PASS gated operator: fingerprint, choices, deny, allow once, shell and stale-ID rejection", flush=True)
    stream, trusted = host.connect(port)
    assert not trusted
    question = guest.until(lambda: guest.call("/system/portal", "TestInspect"), "missing stalled request")[0]
    unit = guest.call("/system/esysmgr", "Get", {"name": "portald"})
    pid = unit["main-pid"]
    assert unit["status"] == "running" and isinstance(pid, int) and pid > 1, unit
    guest.command(f"kill -STOP {pid}")
    print("waiting for kernel authorization expiry with portald suspended", flush=True)
    try:
        time.sleep(2)
    finally:
        guest.command(f"kill -CONT {pid}")
    kernel = guest.call("/system/portal", "TestKernelAuth",
                        {"port": question["port"], "id": question["source_id"]})
    assert kernel["pending_status"] == 0 and kernel["pending_id"] == 0, kernel
    assert kernel["authorize_status"] == -errno.ESTALE, kernel
    guest.until(lambda: not guest.call("/system/portal", "List"), "expired source stayed visible")
    expired = guest.command("busctl call /system/portal TestAnswer " +
                            shlex.quote(json.dumps({"id": question["id"], "choice": 1})) + " || true")
    assert "stale" in expired.lower(), expired
    host.unauthorized(stream)
    stream.close()
    guest.tcp("TcpStop")
    print("PASS kernel expiry prevents late approval while portald is suspended", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    parser.add_argument("--operator-only", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="portal-runtime-", dir=build))
    print("logs:", output, flush=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=portal,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=portal")
    guest = portal.Guest.__new__(portal.Guest)
    if args.operator_only:
        try:
            guest.__init__(build, output, qemu_args=extra,
                           cmdline="loglevel=6 portal_test=1 adb_auth_timeout_ms=1000")
            operator(guest, output, port)
        finally:
            guest.close()
        return
    try:
        guest.__init__(build, output, qemu_args=extra)
        guest.desktop()
        names = guest.command("busctl --json list /system/portal")
        entries = next(json.loads(line) for line in names.splitlines() if line.startswith("["))
        assert not any(entry["name"] in ("TestInspect", "TestAnswer") for entry in entries), entries
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        host = portal.Host(output, "unanswered")
        stream, trusted = host.connect(port)
        assert not trusted
        guest.until(guest.modal, "missing authorization dialog")
        guest_started = guest.get("/kernel/system", "Uptime")["uptime_ns"] // 1000000
        requests = guest.call("/system/portal", "List")
        print("unanswered request:", requests, flush=True)
        expiry = guest_started + requests[0]["remaining"]
        start = time.monotonic()
        while requests:
            requests = guest.call("/system/portal", "List")
            if not requests:
                break
            time.sleep(1)
        elapsed = time.monotonic() - start
        guest_finished = guest.get("/kernel/system", "Uptime")["uptime_ns"] // 1000000
        assert not requests and guest_finished >= expiry, (guest_finished, expiry, requests)
        host.unauthorized(stream)
        assert not guest.modal()
        stream.close()
        print("PASS unanswered TCP host denied after", round(elapsed, 1), "seconds", flush=True)
        stream, trusted = host.connect(port)
        assert not trusted
        guest.until(guest.modal, "missing second authorization dialog")
        guest.tcp("TcpStop")
        guest.until(lambda: not guest.call("/system/portal", "List"), "stop left request active")
        assert not guest.modal()
        stream.close()
        print("PASS TCP stop cancels before the client closes", flush=True)
    finally:
        guest.close()
    gated = output / "operator"
    gated.mkdir()
    guest = portal.Guest.__new__(portal.Guest)
    try:
        guest.__init__(build, gated, qemu_args=extra,
                       cmdline="loglevel=6 portal_test=1 adb_auth_timeout_ms=1000")
        operator(guest, gated, port)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
