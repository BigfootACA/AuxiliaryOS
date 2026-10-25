#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check supported LPI table reuse and rejection before heap initialization."""

import os
from pathlib import Path
import select
import subprocess
import tempfile
import time

TOPDIR = Path(__file__).resolve().parent.parent
OUTPUT = Path(os.environ.get('O', TOPDIR / 'build')).resolve()
QEMU = os.environ.get('QEMU', 'qemu-system-aarch64')
CROSS = os.environ.get('CROSS_COMPILE', 'aarch64-linux-gnu-')


def boot(directory, bits):
    stub = directory / f'lpi-{bits}'
    subprocess.run([CROSS + 'gcc', '-c', '-x', 'assembler-with-cpp',
                    f'-DLPI_ID_BITS={bits}', str(TOPDIR / 'utils/gic-lpi-handoff.S'),
                    '-o', str(stub.with_suffix('.o'))], check=True)
    subprocess.run([CROSS + 'objcopy', '-O', 'binary',
                    str(stub.with_suffix('.o')), str(stub.with_suffix('.bin'))], check=True)
    dtb = directory / 'virt.dtb'
    machine = [QEMU, '-machine', 'virt,gic-version=3', '-accel', 'tcg',
               '-cpu', 'cortex-a72', '-m', '512', '-smp', '4', '-display', 'none',
               '-monitor', 'none', '-no-reboot', '-device', 'virtio-rng-pci']
    if not dtb.exists():
        subprocess.run(machine + ['-machine', f'dumpdtb={dtb}'], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(['dtc', '-I', 'dtb', '-O', 'dtb', '-o', str(dtb), str(dtb)],
                       check=True, stderr=subprocess.DEVNULL)
    command = machine + ['-dtb', str(dtb), '-kernel', str(stub.with_suffix('.bin')),
                         '-device', f'loader,file={OUTPUT / "kernel.kern"},addr=0x40200000,force-raw=on',
                         '-append', 'loglevel=6 driver_selftest=pmu kernel_only_test poweroff_after_test',
                         '-serial', 'stdio']
    data = bytearray()
    with stub.with_suffix('.log').open('wb') as log, stub.with_suffix('.qemu.log').open('wb') as error:
        guest = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=error)
        try:
            end = time.monotonic() + 90
            marker = b'Powering off' if bits == 16 else b'unsupported inherited GIC LPI ID width: 17'
            while marker not in data:
                if time.monotonic() >= end or guest.poll() is not None:
                    raise RuntimeError(f'LPI {bits}: missing {marker!r}; see {log.name}')
                if select.select([guest.stdout], [], [], .2)[0]:
                    chunk = os.read(guest.stdout.fileno(), 65536)
                    data.extend(chunk)
                    log.write(chunk)
                    log.flush()
            if bits == 16:
                assert b'using reserved LPI tables from firmware' in data
                assert b'started 3/3 secondary cpus' in data
                assert b'PANIC' not in data and b'FAIL:' not in data
            else:
                assert b'PANIC' in data
                assert b'mm-heap: initialized' not in data
            print(f'PASS inherited LPI width {bits}: {log.name}', flush=True)
        finally:
            if guest.poll() is None:
                guest.terminate()
            guest.wait(timeout=10)


if __name__ == '__main__':
    OUTPUT.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='gic-lpi-handoff-', dir=OUTPUT))
    for width in (16, 17):
        boot(directory, width)
