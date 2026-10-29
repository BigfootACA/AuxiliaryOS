#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the wireless kernel and IPCBUS client against the QEMU radio peer."""
import argparse
import os
from pathlib import Path
import selectors
import subprocess
import tempfile
import time


def receive(proc, marker, timeout):
    data = bytearray()
    deadline = time.monotonic() + timeout
    with selectors.DefaultSelector() as poll:
        poll.register(proc.stdout, selectors.EVENT_READ)
        while marker not in data:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not poll.select(remaining):
                raise RuntimeError(f"console timeout waiting for {marker!r}: {data[-500:]!r}")
            chunk = os.read(proc.stdout.fileno(), 65536)
            if not chunk:
                raise RuntimeError(f"console closed: {data[-500:]!r}")
            data.extend(chunk)
    return bytes(data)


def send(proc, command):
    proc.stdin.write(command.encode() + b"\n")
    proc.stdin.flush()


def run(build, logs, cpus, accel, cpu, wpa2, sae, virtio_crypto):
    machine = ["qemu-system-aarch64", "-machine", "virt,virtualization=off",
               "-accel", accel, "-cpu", cpu, "-smp", str(cpus),
               "-display", "none", "-monitor", "none", "-no-reboot",
               "-device", "virtio-rng-pci"]
    if virtio_crypto:
        machine += ["-object", "cryptodev-backend-builtin,id=crypt0",
                    "-device", "virtio-crypto-pci,cryptodev=crypt0"]
    dtb = logs / f"wireless-{cpus}.dtb"
    subprocess.run(machine + ["-machine", f"dumpdtb={dtb}"], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["dtc", "-I", "dtb", "-O", "dtb", "-o", str(dtb), str(dtb)],
                   check=True, stderr=subprocess.DEVNULL)
    image = ["-dtb", str(dtb), "-kernel", str(build / "kernel.kern"),
             "-initrd", str(build / "test-initramfs.cpio")]
    kernel_log = logs / f"kernel-{cpus}.log"
    args = "loglevel=6 driver_selftest=wireless,wireless-crypto,crypto-ce,crypto-hash,sae-crypto,rsn,pmf kernel_only_test usb_gadget_functions=adb"
    subprocess.run(machine + image + ["-append", args, "-serial", f"file:{kernel_log}"],
                   check=True, timeout=120, stdout=subprocess.DEVNULL)
    text = kernel_log.read_text()
    for expected in ("cfg80211/mac80211 hwsim self test passed",
                     "CCM vectors and CCMP replay self test passed",
                     "ARM crypto and scalar vectors passed",
                     "portable streaming hash known answers and concurrent updates passed",
                     "SAE kernel agreement and rejection vectors passed",
                     "RSN key hierarchy and rejection vectors passed",
                     "PMF CCMP and BIP-CMAC authentication passed"):
        if expected not in text:
            raise RuntimeError(f"missing {expected}: {kernel_log}")
    if "FAIL" in text or "PANIC" in text or "Unhandled CPU Exception" in text:
        raise RuntimeError(f"kernel regression: {kernel_log}")
    user_log = logs / f"userspace-{cpus}.log"
    command = machine + image + ["-append",
              "loglevel=6 driver_selftest=wireless-hwsim usb_gadget_functions=adb",
              "-chardev", f"stdio,id=con,signal=off,logfile={user_log}",
              "-serial", "chardev:con"]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT) as proc:
        try:
            receive(proc, b"login:", 20)
            send(proc, "root")
            receive(proc, b" / # ", 10)
            for options, request in (
                    ("--ssid aux-hwsim", b"active=1 ssid_length=9 band=all"),
                    ("--passive --band-2ghz", b"active=0 ssid_length=0 band=2.4GHz"),
                    ("", b"active=1 ssid_length=0 band=all")):
                send(proc, f"wifi-test --scan {options}; echo scan-exit=$?")
                output = receive(proc, b" / # ", 30)
                if (request not in output or b"scan-exit=0" not in output or
                        b"2412 MHz" not in output or b"age_ms=" not in output or
                        b"FAIL" in output):
                    raise RuntimeError(f"filtered scan regression: {output!r}")
                if "--band-2ghz" in options and b"4 allowed 2.4 GHz channels" not in output:
                    raise RuntimeError(f"missing registered channels: {output!r}")
            send(proc, "wifi-test")
            output = receive(proc, b" / # ", 30)
            if b"wireless userspace: " not in output or \
                    b" checks, 0 failures" not in output or b"FAIL" in output:
                raise RuntimeError(f"userspace regression: {output.decode(errors='replace')}")
            send(proc, "crypto-test")
            output = receive(proc, b" / # ", 30)
            if b"17 checks, 0 failures" not in output or b"FAIL" in output:
                raise RuntimeError(f"AF_ALG regression: {output.decode(errors='replace')}")
            send(proc, "wifi-test --open")
            output = receive(proc, b" / # ", 30)
            if b"RSN open: kernel authentication passed" not in output:
                raise RuntimeError(f"open station: {output.decode(errors='replace')}")
            for command in ("busctl call /kernel/wireless Phys",
                            "busctl get /kernel/wireless/phy0 Info",
                            "busctl call /kernel/wireless/wlan0 ScanResults"):
                send(proc, command)
                receive(proc, b" / # ", 10)
            send(proc, "poweroff")
            proc.communicate(timeout=15)
            if proc.returncode:
                raise RuntimeError(f"guest exit {proc.returncode}")
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
    print(f"PASS wireless: {cpus} vCPU, kernel and userspace scan/connect", flush=True)
    for protocol in (["WPA2", "SHA256", "PMK"] if wpa2 else []) + (["WPA3", "H2E", "H2E-AUTO", "TOKEN"] if sae else []):
        secure_log = logs / f"{protocol.lower()}-{cpus}.log"
        psk = protocol in ("WPA2", "SHA256", "PMK")
        mode = "mac80211_hwsim_secure" if psk else "mac80211_hwsim_sae mac80211_hwsim_token"
        if protocol == "SHA256":
            mode += " mac80211_hwsim_sha256"
        if protocol in ("H2E", "H2E-AUTO"):
            mode += " mac80211_hwsim_h2e"
        if protocol == "TOKEN":
            mode += " mac80211_hwsim_bad_token"
        option = {"WPA2": "--psk", "SHA256": "--sha256", "PMK": "--pmk", "H2E": "--h2e"}.get(protocol, "--sae")
        label = "psk-sha256" if protocol == "SHA256" else "psk" if psk else "sae"
        command = machine + image + ["-append",
                  f"loglevel=6 driver_selftest=wireless-hwsim {mode} usb_gadget_functions=adb",
                  "-chardev", f"stdio,id=con,signal=off,logfile={secure_log}", "-serial", "chardev:con"]
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT) as proc:
            try:
                receive(proc, b"login:", 30)
                send(proc, "root")
                receive(proc, b" / # ", 10)
                negative = "--protocol-reject" if protocol == "TOKEN" else "--reject"
                send(proc, f"wifi-test {option} {negative}")
                output = receive(proc, b" / # ", 120)
                rejection = "invalid token" if protocol == "TOKEN" else "wrong password"
                if f"RSN {label}: {rejection} rejected".encode() not in output:
                    raise RuntimeError(f"{protocol} negative test: {output.decode(errors='replace')}")
                if protocol == "TOKEN":
                    send(proc, "poweroff")
                    proc.communicate(timeout=15)
                    if proc.returncode:
                        raise RuntimeError(f"guest exit {proc.returncode}")
                    print(f"PASS invalid anti-clogging token: {cpus} vCPU", flush=True)
                    continue
                reconnect = " --reconnect" if not psk else ""
                send(proc, f"wifi-test {option}{reconnect}")
                output = receive(proc, b" / # ", 120)
                expected = f"RSN {label}: kernel authentication passed"
                if expected.encode() not in output:
                    raise RuntimeError(f"{protocol} handshake: {output.decode(errors='replace')}")
                if protocol == "H2E-AUTO" and b"SAE group 19 H2E, RSNXE 0x20" not in output:
                    raise RuntimeError("missing automatic SAE H2E selection")
                peer_protocol = "WPA2" if psk else "WPA3"
                if f"hwsim {peer_protocol} authenticator completed four-way".encode() not in output:
                    raise RuntimeError(f"{protocol} authenticator did not verify message 4")
                if b"hwsim group rekey verified" not in output:
                    raise RuntimeError("missing group rekey result")
                if not psk and b"authenticated BIP disconnect received" not in output:
                    raise RuntimeError("missing PMF end-to-end result")
                if not psk and b"reconnect passed" not in output:
                    raise RuntimeError("missing kernel reconnect result")
                send(proc, "poweroff")
                proc.communicate(timeout=15)
                if proc.returncode:
                    raise RuntimeError(f"guest exit {proc.returncode}")
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
        print(f"PASS {protocol}: {cpus} vCPU, wrong password rejected, four-way/CCMP", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=Path("build-codex"))
    parser.add_argument("--log-dir", type=Path)
    parser.add_argument("--accel", default="kvm")
    parser.add_argument("--cpu", default="host")
    parser.add_argument("--cpus", type=int, nargs="+", default=[1, 4])
    parser.add_argument("--wpa2", action="store_true")
    parser.add_argument("--sae", action="store_true")
    parser.add_argument("--virtio-crypto", action="store_true")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    logs = args.log_dir.resolve() if args.log_dir else Path(tempfile.mkdtemp(prefix="wireless-tests."))
    logs.mkdir(parents=True, exist_ok=True)
    print(f"logs: {logs}", flush=True)
    for cpus in args.cpus:
        run(build, logs, cpus, args.accel, args.cpu, args.wpa2, args.sae, args.virtio_crypto)


if __name__ == "__main__":
    main()
