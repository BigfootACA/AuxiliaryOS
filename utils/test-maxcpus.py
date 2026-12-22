#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the Linux initial CPU bring-up limit with eight possible CPUs."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from qemu_env import capture_guest_cpu, default_guest_cpu

top = Path(__file__).resolve().parent.parent
out = Path(os.environ.get("O", top)).resolve()
qemu = os.environ.get("QEMU", "qemu-system-aarch64")
requested_cpu = capture_guest_cpu()
accel = os.environ.get("QEMU_ACCEL") or subprocess.check_output(
    [str(top / "utils/qemu-accel.sh"), qemu], text=True).strip()
cpu = default_guest_cpu(accel, requested_cpu)
logs = Path(tempfile.mkdtemp(prefix="maxcpus-", dir=out))
print("logs:", logs, flush=True)


def scmi_online():
    dtb = str(logs / "scmi-online.dtb")
    command = [qemu, "-machine", "virt,gic-version=3", "-accel", accel,
               "-cpu", cpu, "-smp", "2", "-m", "1024", "-display", "none",
               "-monitor", "none", "-no-reboot"]
    subprocess.run(command + ["-machine", "dumpdtb=" + dtb], check=True)
    nodes = subprocess.check_output(["fdtget", "-l", dtb, "/cpus"], text=True).splitlines()
    secondary = next("/cpus/" + name for name in nodes if name.startswith("cpu@") and
                     subprocess.check_output(["fdtget", "-t", "x", dtb, "/cpus/" + name, "reg"],
                                             text=True).split()[-1] == "1")
    provider = "/scmi-perf-test"
    phandle = "7f051301"
    subprocess.run(["fdtput", "-c", dtb, provider], check=True)
    subprocess.run(["fdtput", "-t", "x", dtb, provider, "phandle", phandle], check=True)
    subprocess.run(["fdtput", "-t", "x", dtb, provider, "#clock-cells", "1"], check=True)
    subprocess.run(["fdtput", "-t", "x", dtb, secondary, "clocks", phandle, "1"], check=True)
    command += ["-dtb", dtb, "-serial", "stdio", "-kernel", str(out / "kernel.kern"),
                "-initrd", str(out / "test-initramfs.cpio"), "-append",
                "loglevel=6 usb_gadget_functions=adb maxcpus=1 "
                "driver_selftest=scmi-cpu-online kernel_only_test poweroff_after_test"]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    data = result.stdout
    (logs / "scmi-online.log").write_bytes(data)
    assert result.returncode == 0, result.returncode
    assert len(re.findall(rb"Booting secondary CPU", data)) == 1
    assert re.search(rb"SCMI CPU online self test: [1-9][0-9]* passed, 0 failed", data)
    assert b"tests finished, powering off" in data
    assert not re.search(rb"FAIL:|PANIC|Unhandled CPU Exception", data)
    print("SCMI policy created by the late PSCI CPU online transition", flush=True)


if sys.argv[1:] == ["--scmi-online"]:
    scmi_online()
    sys.exit(0)

for limit, online in ((0, 1), (1, 1), (2, 2), (16, 8)):
    command = [qemu, "-machine", "virt,gic-version=3", "-accel", accel,
               "-cpu", cpu, "-smp", "8", "-m", "1024", "-display", "none",
               "-monitor", "none", "-serial", "stdio", "-no-reboot",
               "-kernel", str(out / "kernel.kern"),
               "-initrd", str(out / "test-initramfs.cpio"),
               "-append", f"loglevel=6 usb_gadget_functions=adb maxcpus={limit} "
                          "driver_selftest=dvfs ktest_only=numa poweroff_after_test"]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=180, check=False)
    data = result.stdout
    (logs / f"maxcpus-{limit}.log").write_bytes(data)
    assert result.returncode == 0, (limit, result.returncode)
    assert b"kernel boot completed" in data and b"tests finished, powering off" in data
    assert b"PANIC" not in data and b"Unhandled CPU Exception" not in data
    assert re.search(rb"ktest: [0-9]+ passed, 0 failed", data), limit
    assert re.search(rb"DVFS self test done: [0-9]+ passed, 0 failed", data), limit
    assert len(re.findall(rb"Booting secondary CPU", data)) == online - 1, limit
    if online > 1:
        assert f"started {online - 1}/{online - 1} secondary cpus".encode() in data
    print(f"maxcpus={limit}: {online} CPUs online from eight possible", flush=True)

scmi_online()
