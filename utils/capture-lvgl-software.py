#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Capture software desktop scenes and benchmark reports in QEMU."""

import argparse
import csv
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import socket
import struct
import subprocess
import time


ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("benchmark", ROOT / "utils/test-lvgl-benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def presented(guest, path):
    for _ in range(30):
        if "lvgl-app: first present" in guest.command("cat " + path + "; true"):
            time.sleep(0.2)
            return
        time.sleep(1)
    raise TimeoutError("no first present: " + path)


def capture(args, guest, adb, name):
    remote = "/tmp/reference-" + name + ".png"
    guest.command("screenshot " + remote, timeout=60)
    local = args.output / (name + ".png")
    subprocess.run(adb + ["pull", remote, str(local)], check=True, timeout=60)
    header = local.read_bytes()[:24]
    assert header[:8] == b"\x89PNG\r\n\x1a\n", local
    assert struct.unpack(">II", header[16:24]) == args.size, local
    (args.logs / (name + "-windows.txt")).write_text(
        guest.command("busctl call /desktop/wm/0 List"))
    return {"scene": name, "sha256": hashlib.sha256(local.read_bytes()).hexdigest()}


def instance(args, index, images, reports):
    name = "apps" if index is None else str(index)
    scratch = args.output / ("vm-" + name)
    logs = args.logs / ("vm-" + name)
    scratch.mkdir(exist_ok=True)
    logs.mkdir(exist_ok=True)
    port, server_port = free_port(), free_port()
    while server_port == port:
        server_port = free_port()
    serial = f"127.0.0.1:{port}"
    guest, server = None, None
    with (logs / "adb-server.log").open("w") as server_log:
        try:
            guest = benchmark.Desktop.__new__(benchmark.Desktop)
            guest.__init__(
                args.build, scratch, size=args.size, memory=1024, smp=args.smp,
                logs=logs, cmdline="bootlogo=0", extra_args=[
                    "-nic", "none", "-netdev",
                    f"user,id=refnet,hostfwd=tcp:127.0.0.1:{port}-:5555",
                    "-device", "virtio-net-pci,netdev=refnet",
                    "-rtc", "base=1970-01-01T23:04:00,clock=vm",
                ],
            )
            args.accel = guest.accel
            guest.desktop()
            guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
            guest.command("busctl --json call /kernel/adb TcpStart "
                          "'{\"interface\":\"eth0\",\"port\":5555}'")
            for _ in range(100):
                state = guest.command("busctl --json get /kernel/adb Tcp")
                if '"listening":true' in state or '"listening":1' in state:
                    break
                time.sleep(0.1)
            else:
                raise TimeoutError("virtual ADB TCP listener")
            environment = os.environ.copy()
            environment["ADB_MDNS_AUTO_CONNECT"] = ""
            server = subprocess.Popen([
                "adb", "--one-device", "qemu-lvgl-reference", "-L",
                f"tcp:{server_port}", "server", "nodaemon",
            ], stdout=server_log, stderr=subprocess.STDOUT, env=environment)
            (logs / "adb-server.pid").write_text(str(server.pid) + "\n")
            for _ in range(100):
                if server.poll() is not None:
                    raise RuntimeError("own virtual ADB server exited")
                try:
                    with socket.create_connection(("127.0.0.1", server_port), timeout=0.1):
                        break
                except OSError:
                    time.sleep(0.1)
            else:
                raise TimeoutError("own virtual ADB server listener")
            client = ["adb", "-P", str(server_port)]
            subprocess.run(client + ["connect", serial], check=True, timeout=15)
            adb = client + ["-s", serial]
            subprocess.run(adb + ["wait-for-device"], check=True, timeout=15)
            guest.command("esysctl stop desktop-session")
            guest.command("while pidof desktop-session >/dev/null; do sleep 1; done; true")
            guest.command("while pidof window-manager >/dev/null; do sleep 1; done; true")
            value = json.dumps({"path": "/desktop/shell/dpi", "value": args.dpi})
            guest.command("busctl call /system/config Set " + shlex.quote(value))
            guest.command("export AUX_LV_GFX2D=0")
            guest.command("desktop-session --bootmenu >/tmp/reference-session.log 2>&1 "
                          "& reference_session=$!")
            guest.desktop()
            time.sleep(10)
            guest.command("busctl call /desktop/wm/0 List")
            if index is None:
                images.append(capture(args, guest, adb, "shell"))
                for app, command in (("settings", "settings"),
                                     ("files", "file-manager /"), ("touch", "touch-test")):
                    log = "/tmp/reference-" + app + ".log"
                    guest.command(command + f" >{log} 2>&1 & reference_app=$!")
                    presented(guest, log)
                    time.sleep(2)
                    images.append(capture(args, guest, adb, app))
                    if app != "touch":
                        for key in (15, 28):
                            for pressed in (True, False):
                                value = json.dumps({"code": key, "pressed": pressed})
                                guest.command("busctl call /desktop/wm/0 InjectKey " +
                                              shlex.quote(value))
                        time.sleep(1)
                        images.append(capture(args, guest, adb, app + "-key"))
                    guest.command('kill -TERM "$reference_app"; wait "$reference_app"; true')
            else:
                scene = f"benchmark-{index}"
                log, report = f"/tmp/reference-{index}.log", f"/tmp/reference-{index}.json"
                guest.command(f"lvgl-benchmark --scene {index} --repeat 2 --json {report} "
                              f">{log} 2>&1 & reference_app=$!")
                presented(guest, log)
                images.append(capture(args, guest, adb, scene))
                waited = guest.command('wait "$reference_app"; echo REFERENCE_WAIT:$?; true',
                                       timeout=120)
                assert "REFERENCE_WAIT:0" in waited or "REFERENCE_WAIT:127" in waited, waited
                result = benchmark.read_json(guest, report)
                benchmark.check_result(result, "software", count=1, repeats=2,
                                       first=index, size=args.size)
                assert result["backend"] == "software", result
                (args.logs / (scene + ".json")).write_text(json.dumps(result, indent=2) + "\n")
                reports.append(result)
            guest.command('kill -TERM "$reference_session"; wait "$reference_session"; true')
            guest.poweroff()
            print("PASS software reference", name, flush=True)
        finally:
            if guest:
                guest.close()
            if server and server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True,
                        help="disposable PNG export buffer and virtual-machine scratch")
    parser.add_argument("--logs", type=Path, required=True, help="persistent text evidence")
    parser.add_argument("--size", default="1024x768")
    parser.add_argument("--dpi", type=int, default=96)
    parser.add_argument("--smp", type=int, default=4)
    parser.add_argument("--apps", action="store_true")
    parser.add_argument("--first", type=int, default=0)
    parser.add_argument("--count", type=int, default=16)
    args = parser.parse_args()
    args.size = tuple(map(int, args.size.split("x")))
    assert len(args.size) == 2 and min(args.size) > 0
    assert 0 <= args.first <= 16 and 0 <= args.count <= 16 - args.first
    assert args.apps or args.count
    args.build, args.output, args.logs = (
        path.resolve() for path in (args.build, args.output, args.logs))
    args.output.mkdir(parents=True, exist_ok=True)
    args.logs.mkdir(parents=True, exist_ok=True)
    images, reports = [], []
    if args.apps:
        instance(args, None, images, reports)
    for index in range(args.first, args.first + args.count):
        instance(args, index, images, reports)
    manifest = {
        "size": args.size, "dpi": args.dpi, "smp": args.smp, "accel": args.accel,
        "renderer": "AUX_LV_GFX2D=0", "capture": "WM screenshot via virtual ADB TCP",
        "kernel_sha256": hashlib.sha256((args.build / "kernel.kern").read_bytes()).hexdigest(),
        "initramfs_sha256": hashlib.sha256(
            (args.build / "test-initramfs.cpio").read_bytes()).hexdigest(),
        "images": images,
    }
    (args.logs / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    with (args.logs / "cpu-metrics.csv").open("w") as file:
        writer = csv.writer(file)
        writer.writerow(["index", "name", "samples", "cpu_percent", "fps",
                         "render_us", "flush_us", "total_us", "elapsed_ms"])
        for result in reports:
            scene = result["scenes"][0]
            writer.writerow([scene[key] for key in ("index", "name", "samples", "cpu_percent",
                                                    "fps", "render_us", "flush_us", "total_us")]
                            + [result["total"]["elapsed_ms"]])
    print("Export PNGs with scp -O or rsync before deleting the disposable output.", flush=True)


if __name__ == "__main__":
    main()
