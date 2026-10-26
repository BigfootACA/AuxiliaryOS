#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise modal stacking, absent methods and ADB accept recovery."""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time
from PIL import Image, ImageStat

spec = importlib.util.spec_from_file_location("portal", Path(__file__).with_name("test-portal-desktop.py"))
portal = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portal)


def white_fraction(pixels):
    colors = pixels.getcolors(pixels.width * pixels.height) or []
    return sum(count for count, color in colors if color == (255, 255, 255)) / (pixels.width * pixels.height)


def missing(guest):
    for path in ("/system/portal", "/system/config"):
        started = time.monotonic()
        response = guest.command(f"busctl --timeout 5000 call {path} Missing || true")
        assert "nothing by that name" in response and time.monotonic() - started < 1, response
    response = guest.command("busctl --timeout 5000 call /system/portal TestInspect || true")
    assert "nothing by that name" in response, response
    print("PASS absent methods return ENOENT on running services", flush=True)


def overlay(guest, output):
    modal = guest.question("Visible authorization")
    guest.until(lambda: guest.capture_modal(output, "before"), "initial dialog did not render")
    guest.command("/portal-overlay-test >/var/portal-overlay 2>&1 &")
    guest.until(lambda: "ready" in guest.command("cat /var/portal-overlay"), "ordinary overlay did not start")
    guest.until(lambda: guest.capture_modal(output, "after"), "ordinary overlay hid the dialog")
    with Image.open(output / "after.png") as pixels:
        white = white_fraction(pixels)
        contrast = ImageStat.Stat(pixels.crop((250, 300, 770, 460))).extrema
        assert white < 0.5 and max(high - low for low, high in contrast) > 64, white
    assert guest.modal()["id"] == modal["id"] and guest.modal()["flags"] & 3 == 3
    guest.approval()
    guest.until(lambda: '"choice":1' in guest.command("cat /var/portal-answer"), "visible dialog did not answer")
    guest.until(lambda: not guest.modal(), "answered modal remained open")

    def uncovered():
        path = output / "uncovered.ppm"
        guest.control("screendump", {"filename": str(path)})
        with Image.open(path) as pixels:
            visible = pixels.getpixel((512, 384)) == (255, 255, 255) and white_fraction(pixels) > 0.5
            if visible:
                pixels.save(output / "uncovered.png")
            return visible

    guest.until(uncovered, "ordinary noInput content stopped rendering after the modal closed")
    print("PASS ordinary noInput create/raise cannot cover the visible, focused prompt", flush=True)


def accept_failure(guest, output, port, stop):
    guest.command("ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up")
    generation = guest.call("/kernel/adb", "TcpStart", {"interface": "eth0", "port": 5555})["generation"]

    def failed():
        state = guest.get("/kernel/adb", "Tcp")
        return state if state["generation"] == generation and state["error"] == 12 else None

    state = guest.until(failed, "accept ENOMEM was not reported")
    assert state["enabled"] and not state["listening"], state
    if stop:
        guest.tcp("TcpStop")
        time.sleep(1.5)
        state = guest.get("/kernel/adb", "Tcp")
        assert not state["enabled"] and not state["listening"], state
        print("PASS stop during accept recovery leaves the listener disabled", flush=True)
        return
    state = guest.until(lambda: (s if (s := guest.get("/kernel/adb", "Tcp"))["listening"] else None),
                        "accept failure did not recover", timeout=5)
    assert state["generation"] == generation and state["error"] == 0, state
    host = portal.Host(output, "recovered-host")
    stream, trusted = host.connect(port)
    assert not trusted
    guest.until(guest.modal, "recovered listener did not ask for authorization")
    host.unauthorized(stream)
    guest.tcp("TcpStop")
    stream.close()
    guest.until(lambda: not guest.modal(), "recovered listener stop left an authorization request")
    print("PASS accept ENOMEM publishes failure, reclaims the worker and recovers", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=Path(os.environ.get("O", "build-codex")))
    args = parser.parse_args()
    build = args.build.resolve()
    tempfile.tempdir = str(build)
    output = Path(tempfile.mkdtemp(prefix="portal-security-", dir=build))
    print("logs:", output, flush=True)
    assets = output / "image"
    assets.mkdir()
    (assets / "kernel.kern").symlink_to(build / "kernel.kern")
    shutil.copyfile(build / "initramfs.cpio", assets / "initramfs.cpio")
    shutil.copyfile(build / "user/portal-overlay-test.stripped.elf", assets / "portal-overlay-test")
    (assets / "portal-overlay-test").chmod(0o755)
    subprocess.run(["cpio", "-o", "-A", "-H", "newc", "-F", str(assets / "initramfs.cpio")],
                   input=b"portal-overlay-test\n", cwd=assets, check=True, stdout=subprocess.DEVNULL)
    for stop in (False, True):
        case = output / ("stop" if stop else "recover")
        case.mkdir()
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        extra = ("-nic", "none", "-netdev", f"user,id=portal,hostfwd=tcp:127.0.0.1:{port}-:5555",
                 "-device", "virtio-net-pci,netdev=portal")
        guest = portal.Guest.__new__(portal.Guest)
        try:
            guest.__init__(assets, case, qemu_args=extra, cmdline="loglevel=6 adb_tcp_test_accept_failures=1")
            guest.desktop()
            if not stop:
                missing(guest)
            accept_failure(guest, case, port, stop)
            if not stop:
                overlay(guest, case)
        finally:
            guest.close()
    print("portal security: all checks passed", flush=True)


if __name__ == "__main__":
    main()
