#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure ADB shell credentials over the available TCP transport."""
import importlib.util
import os
from pathlib import Path
import shlex
import socket
import tempfile

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "adb_forward", HERE / "test-adb-forward.py")
adb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(adb)


def check_shell(guest, service):
    command = ("id; grep -E '^(Uid|Gid|Groups|CapEff|CapBnd|NoNewPrivs|AuxRole):' "
               "/proc/self/status")
    output = service.service(f"shell,raw:{command}").decode()
    print("ADB auth=on credentials:")
    print(output, end="")
    lines = output.splitlines()
    assert any(line.startswith("uid=0") for line in lines), output
    fields = {}
    for line in lines:
        if ":" in line:
            key, value = line.split(":", 1)
            fields[key] = value.strip().split()
    assert fields.get("Uid") == ["0"] * 4, fields
    assert fields.get("Gid") == ["0"] * 4, fields
    groups = fields.get("Groups")
    assert groups is not None and all(group == "0" for group in groups), fields
    cap_eff = fields.get("CapEff")
    assert cap_eff is not None and len(cap_eff) == 1 and len(cap_eff[0]) == 16, fields
    assert fields.get("CapEff") == [ROOT_CAPS], fields
    assert fields.get("CapBnd") == [ROOT_CAPS], fields
    assert fields.get("NoNewPrivs") == ["0"], fields
    assert fields.get("AuxRole") == ["none"], fields


ROOT_CAPS = "000001ffffffffff"
ADB_SKIP = 77


def run(build):
    output = Path(tempfile.mkdtemp(prefix="adb-service-creds-", dir=build))
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    extra = ("-nic", "none", "-netdev",
             f"user,id=adb,hostfwd=tcp:127.0.0.1:{port}-:5555",
             "-device", "virtio-net-pci,netdev=adb")
    guest = adb.Guest.__new__(adb.Guest)
    host = adb.Host(output, "service-creds")
    service = None
    try:
        cmdline = "loglevel=6 usb_gadget_functions=adb"
        guest.__init__(build, output, qemu_args=extra, cmdline=cmdline,
                       initrd="test-initramfs.cpio")
        adb_objects = guest.command("busctl --json list /kernel/adb")
        if '"name":"Tcp"' not in adb_objects:
            print("SKIP ADB credential matrix: TCP transport is not in this image")
            return ADB_SKIP
        guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
        guest.command("mkdir -p /etc/adb; : >/etc/adb/adb_keys")
        key = host.public.decode()
        for offset in range(0, len(key), 64):
            guest.command(f"printf '%s' {shlex.quote(key[offset:offset + 64])} "
                          ">>/etc/adb/adb_keys")
        guest.command("printf '\\n' >>/etc/adb/adb_keys; chmod 600 /etc/adb/adb_keys")
        guest.tcp("TcpStart", {"interface": "eth0", "port": 5555})
        service = adb.Forward(host, port, guest)
        check_shell(guest, service)
    finally:
        if service:
            service.stream.close()
        guest.close()


def main():
    build = Path(os.environ.get("O", ".")).resolve()
    rc = run(build)
    if rc == ADB_SKIP:
        return rc
    print("SKIP ADB auth-off credential matrix: TCP transport has no no_auth; USB gadget required")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
