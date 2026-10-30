#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise VirtIO-GPU hotplug through QEMU's VNC desktop resize."""

import argparse
import hashlib
import json
import re
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from efi_input_qmp import EfiInputQmp


def exact(connection, length, deadline):
    data = b""
    while len(data) < length:
        if time.monotonic() >= deadline:
            raise RuntimeError(f"short read: wanted {length}, got {len(data)}")
        chunk = connection.recv(length - len(data))
        if not chunk:
            raise RuntimeError("VNC connection closed")
        data += chunk
    return data


def connect_vnc(path, deadline):
    connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    connection.settimeout(0.1)
    while True:
        try:
            connection.connect(path)
            break
        except (FileNotFoundError, ConnectionRefusedError):
            if time.monotonic() >= deadline:
                connection.close()
                raise RuntimeError("VNC socket did not become available") from None
            time.sleep(0.01)
    version = exact(connection, 12, deadline)
    if not version.startswith(b"RFB 003.") or not version.endswith(b"\n"):
        raise RuntimeError(f"invalid VNC version: {version!r}")
    connection.sendall(b"RFB 003.008\n")
    count = exact(connection, 1, deadline)[0]
    if not count:
        length = struct.unpack("!I", exact(connection, 4, deadline))[0]
        raise RuntimeError(f"VNC refused connection: {exact(connection, length, deadline)!r}")
    kinds = exact(connection, count, deadline)
    if 1 not in kinds:
        raise RuntimeError(f"VNC needs authentication: {sorted(kinds)}")
    connection.sendall(b"\x01")
    result = struct.unpack("!I", exact(connection, 4, deadline))[0]
    if result:
        raise RuntimeError(f"VNC security failed: {result}")
    connection.sendall(b"\x01")
    server = exact(connection, 24, deadline)
    width, height = struct.unpack("!HH", server[:4])
    name_length = struct.unpack("!I", server[20:24])[0]
    name = exact(connection, name_length, deadline)
    connection.sendall(struct.pack("!BBH", 2, 0, 1) + struct.pack("!i", -308))
    print(f"VNC: {width}x{height} {name.decode('utf-8', 'replace')}")
    return connection


def vnc_desktop_size(connection, width, height):
    screen = struct.pack("!IHHHHI", 0, 0, 0, width, height, 0)
    connection.sendall(struct.pack("!BBHHBB", 251, 0, width, height, 1, 0) + screen)


def vnc_wait_desktop_reply(connection, deadline):
    while True:
        kind = exact(connection, 1, deadline)[0]
        if kind == 2:
            continue
        if kind != 0:
            raise RuntimeError(f"unexpected VNC message while resizing: {kind}")
        exact(connection, 1, deadline)
        count = struct.unpack("!H", exact(connection, 2, deadline))[0]
        for _ in range(count):
            x, y, width, height, encoding = struct.unpack(
                "!HHHHi", exact(connection, 12, deadline)
            )
            if encoding != -308:
                raise RuntimeError(f"unexpected VNC update encoding: {encoding}")
            screens = exact(connection, 4, deadline)[0]
            exact(connection, screens * 16, deadline)
            if y not in (0, 4):
                raise RuntimeError(
                    f"VNC desktop resize rejected ({y}) for {width}x{height}"
                )
            return y


def wait_log(path, pattern, offset, deadline):
    base = offset
    pending = b""
    while time.monotonic() < deadline:
        try:
            size = path.stat().st_size
        except FileNotFoundError:
            time.sleep(0.02)
            continue
        if size > offset:
            with path.open("rb") as stream:
                stream.seek(offset)
                pending += stream.read(size - offset)
            offset = size
        match = re.search(pattern, pending)
        if match:
            return match, base + match.end()
        time.sleep(0.02)
    raise RuntimeError(f"serial timeout waiting for {pattern!r}")


def screendump(qmp, path):
    qmp.command("screendump", {"filename": str(path), "format": "ppm"})
    data = path.read_bytes()
    position = 0
    fields = []
    while len(fields) < 4:
        while position < len(data) and data[position] in b" \t\r\n":
            position += 1
        if position < len(data) and data[position] == ord("#"):
            position = data.index(b"\n", position) + 1
            continue
        end = position
        while end < len(data) and data[end] not in b" \t\r\n":
            end += 1
        fields.append(data[position:end])
        position = end
    if fields[0] != b"P6" or fields[3] != b"255":
        raise RuntimeError(f"unexpected screenshot format: {fields}")
    width, height = int(fields[1]), int(fields[2])
    position += 2 if data[position:position + 2] == b"\r\n" else 1
    pixels = data[position:]
    if len(pixels) != width * height * 3:
        raise RuntimeError(f"invalid screenshot size: {width}x{height}")
    nonblack = sum(1 for i in range(0, len(pixels), 3) if any(pixels[i:i + 3]))
    return {
        "width": width,
        "height": height,
        "nonblack": nonblack,
        "sha256": hashlib.sha256(pixels).hexdigest(),
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--initrd", required=True, type=Path)
    parser.add_argument("--workdir", required=True, type=Path)
    parser.add_argument("--accel", default="kvm")
    parser.add_argument("--cpu", default="host")
    parser.add_argument("--vcpus", default=2, type=int)
    parser.add_argument("--memory", default="512M")
    parser.add_argument("--gic-version", choices=("2", "3"), default="3")
    parser.add_argument("--backend", choices=("virtio", "ramfb"), default="virtio")
    parser.add_argument("--sizes", default="640x480,800x600,1024x768,0x0,800x600")
    args = parser.parse_args()
    args.workdir.mkdir(parents=True, exist_ok=True)
    dtb = args.workdir / "display-hotplug.dtb"
    serial = args.workdir / "display-hotplug.log"
    qmp_path = args.workdir / "display-hotplug.qmp"
    vnc_path = args.workdir / "display-hotplug.vnc"
    machine = [
        f"virt,virtualization=off,gic-version={args.gic_version}", "-accel", args.accel,
        "-cpu", args.cpu, "-smp", str(args.vcpus), "-m", args.memory,
        "-device", "virtio-rng-pci",
    ]
    if args.backend == "ramfb":
        machine += ["-device", "ramfb"]
    else:
        machine += ["-device", "virtio-gpu-pci,xres=320,yres=240,edid=on"]
    dump = [args.qemu, "-machine", *machine, "-display", "none",
            "-machine", f"dumpdtb={dtb}", "-monitor", "none", "-no-reboot"]
    subprocess.run(dump, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
        check=True,
    )
    command = [
        args.qemu, "-machine", *machine, "-display", f"vnc=unix:{vnc_path}",
        "-monitor", "none", "-no-reboot", "-nic", "none", "-dtb", str(dtb),
        "-kernel", str(args.kernel), "-initrd", str(args.initrd),
        "-append", "loglevel=6 rdinit=/bin/sh usb_gadget_functions=adb",
        "-chardev", f"socket,id=display_serial,path={serial}.sock,server=on,wait=off,logfile={serial}",
        "-serial", "chardev:display_serial", "-qmp", f"unix:{qmp_path},server=on,wait=off",
    ]
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    qmp = None
    vnc = None
    evidence = {"sizes": [], "screenshots": []}
    try:
        deadline = time.monotonic() + 30
        if args.backend == "ramfb":
            match, offset = wait_log(
                serial, rb"QEMU RAM framebuffer ([0-9]+)x([0-9]+) XRGB8888 at 0x[0-9a-f]+",
                0, deadline
            )
            scanout = (int(match.group(1)), int(match.group(2)))
        else:
            match, offset = wait_log(
                serial, rb"VirtIO GPU scanout 0: 320x240 BGRA8888", 0, deadline
            )
        print(match.group(0).decode())
        deadline = time.monotonic() + 10
        while not qmp_path.exists() or not vnc_path.exists():
            if time.monotonic() >= deadline:
                raise RuntimeError("QEMU control sockets did not become available")
            time.sleep(0.02)
        qmp = EfiInputQmp(str(qmp_path))
        vnc = connect_vnc(str(vnc_path), deadline)
        if args.backend == "ramfb":
            wait_log(serial, rb"console0: vconsole initialized", offset,
                     time.monotonic() + 20)
            time.sleep(0.5)
            width, height = scanout
            image = args.workdir / f"display-ramfb-{width}x{height}.ppm"
            shot = screendump(qmp, image)
            if (shot["width"], shot["height"]) != (width, height):
                raise RuntimeError(f"screenshot dimensions {shot} do not match {width}x{height}")
            if shot["nonblack"] < 100:
                raise RuntimeError(f"RAMFB screenshot at {width}x{height} is blank: {shot}")
            evidence = {
                "backend": "ramfb",
                "scanout": {"width": width, "height": height},
                "screenshots": [{"file": image.name, **shot}],
            }
            (args.workdir / "display-hotplug.json").write_text(
                json.dumps(evidence, indent=2) + "\n"
            )
            print(json.dumps(evidence, indent=2))
        else:
            sizes = []
            for item in args.sizes.split(","):
                width, height = (int(value) for value in item.split("x", 1))
                sizes.append((width, height))
            for index, (width, height) in enumerate(sizes):
                vnc_desktop_size(vnc, width, height)
                vnc_wait_desktop_reply(vnc, time.monotonic() + 5)
                if not width or not height:
                    match, offset = wait_log(serial, rb"scanout 0 disconnected", offset,
                                             time.monotonic() + 20)
                    print(match.group(0).decode())
                    match, offset = wait_log(
                        serial, rb"[0-9]+/[0-9]+ active scanouts after display change",
                        offset, time.monotonic() + 20
                    )
                    print(match.group(0).decode())
                    continue
                pattern = rb"VirtIO GPU scanout 0: %dx%d BGRA8888" % (width, height)
                match, offset = wait_log(serial, pattern, offset, time.monotonic() + 20)
                print(match.group(0).decode())
                match, offset = wait_log(serial, rb"scanout 0 active %dx%d, [0-9]+ modes, ([0-9]+) frames"
                                         % (width, height), offset, time.monotonic() + 20)
                frames = int(match.group(1))
                if frames < 1:
                    raise RuntimeError("reconnected scanout has no presented frames")
                time.sleep(0.5)
                image = args.workdir / f"display-{index}-{width}x{height}.ppm"
                shot = screendump(qmp, image)
                if (shot["width"], shot["height"]) != (width, height):
                    raise RuntimeError(f"screenshot dimensions {shot} do not match {width}x{height}")
                if shot["nonblack"] < 100:
                    raise RuntimeError(f"screenshot at {width}x{height} is blank: {shot}")
                evidence["sizes"].append({"width": width, "height": height, "frames": frames})
                evidence["screenshots"].append({"file": image.name, **shot})
            (args.workdir / "display-hotplug.json").write_text(
                json.dumps(evidence, indent=2) + "\n"
            )
            print(json.dumps(evidence, indent=2))
    finally:
        if qmp is not None:
            try:
                qmp.command("quit")
            except Exception:
                process.terminate()
            qmp.close()
        if vnc is not None:
            vnc.close()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=5)
        output = process.stdout.read().decode("utf-8", "replace")
        if output:
            print(output, file=sys.stderr)
        if process.returncode:
            raise SystemExit(process.returncode)


if __name__ == "__main__":
    main()
