#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the ADB account and enforcing service policy on QEMU."""
import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import socket
import subprocess
import struct
import tempfile
import qemu_dtb

spec = importlib.util.spec_from_file_location(
    "adb_forward", Path(__file__).with_name("test-adb-forward.py"))
adb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(adb)

STATUS_ENDPOINT = "auxinstall.status.v1"
STATUS_SERVICE = "localabstract:" + STATUS_ENDPOINT


def shell_v2(data):
    channels = (bytearray(), bytearray(), bytearray())
    at = 0
    while at < len(data):
        channel, size = struct.unpack_from("<BI", data, at)
        at += 5
        assert 1 <= channel <= 3 and size <= len(data) - at, data
        channels[channel - 1].extend(data[at:at + size])
        at += size
    assert len(channels[2]) == 1, data
    return bytes(channels[0]), bytes(channels[1]), channels[2][0]


def check_ids(svc, uid):
    command = "grep -E '^(Uid|Gid):' /proc/self/status"
    value = str(uid).encode()
    expected = [[b"Uid:"] + [value] * 4, [b"Gid:"] + [value] * 4]
    output, error, status = shell_v2(svc.service(f"shell,v2,raw:{command}", keep=True))
    assert not error and status == 0, (output, error, status)
    assert [line.split() for line in output.splitlines()] == expected, output
    output = svc.service(f"exec:{command}", keep=True)
    assert [line.split() for line in output.splitlines()] == expected, output


def check_root(guest, svc, report_key):
    result = svc.service("root:", keep=True)
    assert result == b"adbd is running as root\n", result
    guest.command("adb-peer-test report adb-account 2 >/tmp/adb-account.log 2>&1 &")
    guest.until(lambda: "ready" in guest.command("cat /tmp/adb-account.log"),
                "ADB account fixture to listen")
    destination = "localabstract:adb-account"
    check_ids(svc, 0)
    result = shell_v2(svc.service(f"shell,v2,raw:cat {report_key} >/dev/null", keep=True))
    assert result == (b"", b"", 0), result
    assert svc.service(destination, keep=True) == b"2000 2000\n"

    svc.open("exec:printf ready; exec sleep 60")
    assert svc.read(5) == b"ready"
    old_local, old_device = svc.local, svc.device
    svc.local += 1
    svc.open("unroot:")
    wait = adb.Wait("unroot closes the active root stream")
    closed = False
    result = bytearray()
    for _ in wait.poll(svc.state):
        command, sender, receiver, payload = svc.receive(wait)
        if (command, sender, receiver) == (adb.CLSE, old_device, old_local):
            closed = True
        elif (sender, receiver) == (svc.device, svc.local):
            if command == adb.WRTE:
                svc.send(adb.OKAY, svc.local, svc.device, wait=wait)
                result.extend(payload)
            elif command == adb.CLSE:
                break
    assert closed and result == b"adbd is running as shell\n", (closed, result)
    svc.device = 0
    svc.local += 1
    check_ids(svc, 2000)
    assert svc.service(destination, keep=True) == b"2000 2000\n"
    print("PASS adb root changes shell and exec but local forwarding stays shell",
          flush=True)


def check_shell_sockets(guest, svc):
    guest.command("adb-peer-test listen-root adb-root-only 1 >/tmp/adb-root-abstract.log 2>&1 &")
    guest.command("adb-peer-test listen-root /tmp/adb-root-only.sock 1 >/tmp/adb-root-path.log 2>&1 &")
    guest.command("adb-peer-test listen adb-shell-only 1 >/tmp/adb-root-shell.log 2>&1 &")
    for kind in ("abstract", "path", "shell"):
        guest.until(lambda: "ready" in guest.command(f"cat /tmp/adb-root-{kind}.log"),
                    f"{kind} fixture to listen")
    assert "0:0 600" in guest.command(
        "stat -c '%u:%g %a' /tmp/adb-root-only.sock").splitlines()
    assert svc.service("localabstract:adb-root-only", keep=True) == b"denied\n"
    assert svc.service("localfilesystem:/tmp/adb-root-only.sock", keep=True) == b""
    assert svc.service("localabstract:adb-shell-only", keep=True) == b"2000 2000\n"
    print("PASS ADB forwarding uses UID/GID 2000 and root-only sockets deny it",
          flush=True)


def stop_status_service(guest):
    guest.call("/system/esysmgr", "Stop", {"name": "auxinstall"})
    guest.until(
        lambda: guest.call("/system/esysmgr", "Get", {"name": "auxinstall"})[
            "status"] == "stopped",
        "auxinstall status service to stop")


def check_services(guest, svc, enforcing):
    try:
        check_ids(svc, 2000)
        print("PASS ADB shell_v2 and exec use the shell UID and GID", flush=True)

        tty = svc.service("shell,pty:tty", keep=True)
        assert tty.startswith(b"/dev/pts/") and tty.endswith(b"\n"), tty
        print("PASS enforcing ADB shell allocates /dev/pts/N and reports a tty",
              flush=True)

        guest.command("echo private >/tmp/adb-root-only && chmod 600 /tmp/adb-root-only")
        result = shell_v2(svc.service(
            "shell,v2,raw:cat /tmp/adb-root-only", keep=True))
        assert not result[0] and result[2] != 0, result
        result = shell_v2(svc.service(
            "shell,v2,raw:busctl --json call /kernel/adb TcpStop", keep=True))
        assert b"permission denied" in result[1].lower() and result[2] != 0, result
        print("PASS ADB shell cannot read root files or call the root TCP method",
              flush=True)

        report_key = "/etc/auxinstall/report.key"
        guest.command(
            f"mkdir -p /etc/auxinstall && chmod 0755 /etc/auxinstall && "
            f"(umask 077; dd if=/dev/zero of={report_key} bs=32 count=1 2>/dev/null) "
            f"&& chmod 0400 {report_key}")
        metadata = guest.command(f"stat -c '%u:%g %a %s' {report_key}")
        assert "0:0 400 32" in metadata.splitlines(), metadata
        guest.command(f"cat {report_key} >/dev/null")
        command = f"cat {report_key} >/dev/null"
        output, error, status = shell_v2(svc.service(f"shell,v2,raw:{command}", keep=True))
        assert not output and b"permission denied" in error.lower() and status != 0, (
            output, error, status)
        result = svc.service(
            f"exec:{command} 2>/dev/null && echo readable || echo blocked", keep=True)
        assert result == b"blocked\n", result
        print("PASS shell_v2 and exec cannot read root:root 0400 report.key", flush=True)

        result = shell_v2(svc.service(
            "shell,v2,raw:/bin/adb-shell-guard --selftest", keep=True))
        assert result == (b"adb shell guard selftest: 16 passed, 0 failed\n",
                          b"", 0), result
        print("PASS ADB pre-exec guard rejects every injected credential mismatch",
              flush=True)

        if not enforcing:
            check_shell_sockets(guest, svc)
            check_root(guest, svc, report_key)

        result = shell_v2(svc.service("shell,v2,raw:adb-peer-test check-ids", keep=True))
        assert result == (b"2000 2000 1\n", b"", 0), result
        stop_status_service(guest)
        guest.command(f"adb-peer-test listen {STATUS_ENDPOINT} 3 >/tmp/adb-peer.log 2>&1 &")
        guest.until(lambda: "ready" in guest.command("cat /tmp/adb-peer.log"),
                    "root abstract fixture to listen")
        result = svc.service(STATUS_SERVICE, keep=True)
        assert result == b"2000 2000\n", result
        result = shell_v2(svc.service(
            f"shell,v2,raw:adb-peer-test connect {STATUS_ENDPOINT}", keep=True))
        assert result == (b"2000 2000\n", b"", 0), result
        guest.command(f"adb-peer-test other-user {STATUS_ENDPOINT} > /tmp/adb-peer-other")
        assert "denied" in guest.command("cat /tmp/adb-peer-other")
        guest.until(lambda: "done" in guest.command("cat /tmp/adb-peer.log"),
                    "root abstract fixture to exit")
        print("PASS root server sees shell peer credentials and denies unrelated users",
              flush=True)

        guest.command(f"adb-peer-test impersonate {STATUS_ENDPOINT} 1 >/tmp/adb-fake.log 2>&1 &")
        guest.until(lambda: "ready" in guest.command("cat /tmp/adb-fake.log"),
                    "non-root abstract fixture to listen")
        assert not svc.service(STATUS_SERVICE, keep=True)
        print("PASS ADB rejects a non-root listener for the status endpoint", flush=True)

        if enforcing:
            for destination in ("reboot:", "root:", "unroot:", "sync:", "tcp:23456",
                                "reverse:list-forward", "localfilesystem:/tmp/adb-a",
                                "localabstract:auxinstall-extra"):
                svc.send(adb.OPEN, svc.local, 0, destination.encode() + b"\0")
                reply = svc.receive()
                assert reply == (adb.CLSE, 0, svc.local, b""), (destination, reply)
                svc.local += 1
            print("PASS enforcing rejects direct privileged and unlisted services",
                  flush=True)
        else:
            svc.open("sync:")
            path = report_key.encode()
            svc.write(struct.pack("<4sI", b"RECV", len(path)) + path)
            header = svc.read(8)
            assert header.startswith(b"FAIL"), header
            print("PASS ADB sync cannot read report.key", flush=True)
    finally:
        svc.stream.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", ".")))
    parser.add_argument("--enforcing", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    output = Path(tempfile.mkdtemp(prefix="adb-shell-user-", dir=build))
    print("logs:", output, flush=True)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev", f"user,id=adb,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=adb")
    guest = adb.Guest.__new__(adb.Guest)
    try:
        serial = os.environ.get("AUX_QEMU_SERIAL")
        if serial:
            dump = qemu_dtb.dump

            def dump_with_serial(command, path):
                dump(command, path)
                subprocess.run(["fdtput", "-t", "s", str(path), "/",
                                "serial-number", serial], check=True)

            qemu_dtb.dump = dump_with_serial
        cmdline = "loglevel=6 usb_gadget_functions=adb"
        if args.enforcing:
            cmdline += " adb_tcp_port=5555 adb_tcp_interface=eth0 adb_tcp_test_accept_failures=4"
        guest.__init__(build, output, qemu_args=extra, cmdline=cmdline,
                       initrd=os.environ.get("ADB_TEST_INITRD", "test-initramfs.cpio"))
        if "ADB_TEST_INITRD" in os.environ:
            guest.command("esysctl stop auxinstall")
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        if args.enforcing:
            state = guest.get("/kernel/adb", "Tcp")
            if "ADB_TEST_INITRD" not in os.environ:
                assert state["generation"] == 0 and not state["listening"], state
                print("PASS enforcing ignores the ADB TCP boot switches", flush=True)
        private = os.environ.get("ADB_TEST_PRIVATE")
        host = adb.Host(output, "shell-user", Path(private) if private else None)
        guest.command("mkdir -p /etc/adb; : >/etc/adb/adb_keys")
        key = host.public.decode()
        for offset in range(0, len(key), 64):
            chunk = shlex.quote(key[offset:offset + 64])
            guest.command(f"printf '%s' {chunk} >>/etc/adb/adb_keys")
        guest.command("printf '\\n' >>/etc/adb/adb_keys; chmod 600 /etc/adb/adb_keys")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        check_services(guest, adb.Forward(host, port, guest), args.enforcing)
    finally:
        guest.close()


if __name__ == "__main__":
    main()
