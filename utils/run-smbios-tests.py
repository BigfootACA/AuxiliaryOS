#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the SMBIOS translator and external loading in QEMU."""
import argparse
import os
import pathlib
import re
import selectors
import subprocess
import time


def command(build, cpus, extra):
    qemu = os.environ.get("QEMU", "qemu-system-aarch64")
    accel = subprocess.check_output(["utils/qemu-accel.sh", qemu], text=True).strip()
    cpu = "host" if accel == "kvm" else "cortex-a710"
    return [qemu, "-machine", "virt,virtualization=off", "-accel", accel,
            "-cpu", cpu, "-m", "512M", "-smp", str(cpus), "-display", "none",
            "-monitor", "none", "-no-reboot", "-serial", "stdio",
            "-kernel", str(build / "kernel.kern"), "-initrd", str(build / "test-initramfs.cpio"),
            "-append", "loglevel=6 " + extra]


def selftest(build, logs, cpus):
    result = subprocess.run(command(build, cpus, "driver_selftest=smbios-dt,firmware-tables kernel_only_test"),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    output = result.stdout.decode(errors="replace")
    (logs / f"selftest-smp{cpus}.log").write_text(output)
    assert result.returncode == 0, output[-3000:]
    assert re.search(r"SMBIOS DT self test done: \d+ passed, 0 failed", output), output[-5000:]
    assert "FAIL:" not in output and "PANIC" not in output, output[-5000:]
    print(f"PASS: SMBIOS kernel tests SMP{cpus}", flush=True)


def external(build, logs, boot):
    extra = "rdinit=/bin/sh"
    if boot:
        extra += " smbios_dtb=/smbios-test.dtb"
    process = subprocess.Popen(command(build, 1, extra), stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()

    def until(pattern, start=0):
        deadline = time.monotonic() + 120
        while not re.search(pattern, output[start:]):
            remaining = deadline - time.monotonic()
            assert remaining > 0, output[-5000:].decode(errors="replace")
            events = selector.select(remaining)
            assert events, "serial response timed out"
            chunk = os.read(process.stdout.fileno(), 65536)
            assert chunk, output[-5000:].decode(errors="replace")
            output.extend(chunk)
        return output[start:].decode(errors="replace")

    def shell(text, number):
        start = len(output)
        process.stdin.write(f"{text}; echo SMBIOS_DONE_{number}\n".encode())
        process.stdin.flush()
        return until(rb"\r?\nSMBIOS_DONE_" + str(number).encode() + rb"\r?\n", start)

    try:
        until(rb"(?:#|\$) ")
        first = shell("smbiosctl show", 1)
        assert ("External SMBIOS fixture" in first) == boot, first
        loaded = shell("smbiosctl load /smbios-test.dtb && smbiosctl show", 2)
        assert "External SMBIOS fixture" in loaded and "source=/smbios-test.dtb" in loaded, loaded
        rejected = shell("smbiosctl load /etc/passwd; smbiosctl show", 3)
        assert "External SMBIOS fixture" in rejected and "smbiosctl:" in rejected, rejected
        cleared = shell("smbiosctl clear && smbiosctl show", 4)
        assert "External SMBIOS fixture" not in cleared and "source=baseline" in cleared, cleared
        process.stdin.write(b"poweroff\n")
        process.stdin.flush()
        process.wait(timeout=30)
        print(f"PASS: external boot={boot}, load, reject, show, clear", flush=True)
    finally:
        if process.poll() is None:
            process.kill()
        process.wait()
        selector.close()
        (logs / f"external-boot-{int(boot)}.log").write_bytes(output)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.environ.get("O", "build-codex"))
    parser.add_argument("--logs", default="agents/smbios-qemu")
    args = parser.parse_args()
    build = pathlib.Path(args.build).resolve()
    logs = pathlib.Path(args.logs)
    logs.mkdir(parents=True, exist_ok=True)
    for cpus in (1, 4):
        selftest(build, logs, cpus)
    external(build, logs, False)
    external(build, logs, True)


if __name__ == "__main__":
    main()
