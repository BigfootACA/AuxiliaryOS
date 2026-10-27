#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Repeat real UEFI scheduler boots and preserve CPU state on a stall."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("build", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--runs", type=int, default=24)
parser.add_argument("--case", choices=["scheduler", "kernel"], default="scheduler")
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=True)
root = Path(__file__).resolve().parents[2]
cmdline = "loglevel=6 bootlogo=0 console=ttyS0 sched_selftest kernel_only_test usb_gadget_functions=adb"
if args.case == "kernel":
    cmdline = cmdline.replace("sched_selftest", "mm_selftest sched_selftest")
assert cmdline.split().count("usb_gadget_functions=adb") == 1
results = []
for number, cpus in enumerate([4] * args.runs + [1] * 4 + [2] * 4):
    run = args.output / f"run-{number:02d}-smp{cpus}"
    run.mkdir()
    esp = run / "esp"
    (esp / "EFI/BOOT").mkdir(parents=True)
    shutil.copyfile(args.build / "kernel.kern", esp / "EFI/BOOT/BOOTX64.EFI")
    shutil.copyfile(args.build / "test-initramfs.cpio", esp / "initramfs.cpio")
    (esp / "cmdline.txt").write_text(cmdline + "\n")
    shutil.copyfile("/usr/share/edk2/x64/OVMF_VARS.4m.fd", run / "vars.fd")
    qmp = run / "qmp"
    gdb = run / "gdb"
    command = [
        "qemu-system-x86_64", "-machine", "q35", "-accel", "kvm", "-cpu", "host",
        "-smp", str(cpus), "-m", "512", "-display", "none", "-no-reboot",
        "-drive", "if=pflash,format=raw,unit=0,file=/usr/share/edk2/x64/OVMF_CODE.4m.fd,readonly=on",
        "-drive", f"if=pflash,format=raw,unit=1,file={run}/vars.fd",
        "-drive", f"file=fat:rw:{esp},format=raw", "-serial", f"file:{run}/serial.log",
        "-qmp", f"unix:{qmp},server=on,wait=off", "-gdb", f"unix:{gdb},server=on,wait=off",
        "-vga", "none", "-device", "virtio-gpu-pci,disable-legacy=on,xres=1024,yres=768",
        "-device", "virtio-tablet-pci", "-device", "virtio-keyboard-pci",
        "-device", "virtio-rng-pci,disable-legacy=on",
    ]
    with (run / "qemu.log").open("w") as output:
        process = subprocess.Popen(command, stdout=output, stderr=output)
        (run / "pid").write_text(str(process.pid))
        try:
            process.wait(timeout=25)
        except subprocess.TimeoutExpired:
            with (run / "cpu-dump.txt").open("w") as dump:
                subprocess.run(["python3", str(root / "utils/x86_64/dump-qemu.py"), str(qmp)],
                               stdout=dump, stderr=subprocess.STDOUT, timeout=10)
            with (run / "gdb.txt").open("w") as dump:
                commands = [
                    "set pagination off", f"target remote {gdb}", "info threads",
                    "thread apply all info registers", "thread apply all bt",
                    "p sched_lock", "p sched_cpus", "p sched_enabled",
                    "p pending_vector", "p event", "p clockevent_cpus", "p online",
                    "p generation", "p targets", "detach",
                ]
                invocation = ["gdb", "-q", "-n", "-batch", str(args.build / "kernel.thin.elf")]
                for command in commands:
                    invocation += ["-ex", command]
                subprocess.run(invocation, stdout=dump, stderr=subprocess.STDOUT, timeout=20)
            process.terminate()
            process.wait(timeout=10)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    log = (run / "serial.log").read_text(errors="replace")
    passed = "scheduler self test done: 86 passed, 0 failed" in log and "Powering off" in log
    results.append({"run": number, "cpus": cpus, "passed": passed})
    (args.output / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    print(f"run {number} smp={cpus}: {'PASS' if passed else 'STALL/FAIL'}", flush=True)
    shutil.rmtree(esp)
    if not passed:
        break
