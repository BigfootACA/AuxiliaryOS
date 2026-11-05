#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the Linux initial CPU bring-up limit with eight possible CPUs."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

top = Path(__file__).resolve().parent.parent
out = Path(os.environ.get("O", top)).resolve()
qemu = os.environ.get("QEMU", "qemu-system-aarch64")
accel = subprocess.check_output([str(top / "utils/qemu-accel.sh"), qemu], text=True).strip()
cpu = os.environ.get("QEMU_CPU") or ("host" if accel == "kvm" else "cortex-a710")
logs = Path(tempfile.mkdtemp(prefix="maxcpus-", dir=out))
print("logs:", logs, flush=True)
for limit, online in ((0, 1), (1, 1), (2, 2), (16, 8)):
    command = [qemu, "-machine", "virt,gic-version=3", "-accel", accel,
               "-cpu", cpu, "-smp", "8", "-m", "1024", "-display", "none",
               "-monitor", "none", "-serial", "stdio", "-no-reboot",
               "-kernel", str(out / "kernel.kern"),
               "-initrd", str(out / "test-initramfs.cpio"),
               "-append", f"loglevel=6 usb_gadget_functions=adb maxcpus={limit} "
                          "ktest_only=numa poweroff_after_test"]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=180, check=False)
    data = result.stdout
    (logs / f"maxcpus-{limit}.log").write_bytes(data)
    assert result.returncode == 0, (limit, result.returncode)
    assert b"kernel boot completed" in data and b"tests finished, powering off" in data
    assert b"PANIC" not in data and b"Unhandled CPU Exception" not in data
    assert re.search(rb"ktest: [0-9]+ passed, 0 failed", data), limit
    assert len(re.findall(rb"Booting secondary CPU", data)) == online - 1, limit
    if online > 1:
        assert f"started {online - 1}/{online - 1} secondary cpus".encode() in data
    print(f"maxcpus={limit}: {online} CPUs online from eight possible", flush=True)
