#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Format virtio partitions in AuxiliaryOS and verify the same bytes on Linux."""
import argparse
import contextlib
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import tempfile
import time

import qemu_dtb

MIB = 1 << 20
OUTPUT = Path(os.environ['O']).resolve()
QEMU = os.environ.get('QEMU', 'qemu-system-aarch64')


def run(*args, **kw):
    return subprocess.run(args, check=True, **kw)


def mbr_disk(path, sector, parts, total_bytes):
    mbr = bytearray(512)
    mbr[510:] = b'\x55\xaa'
    with path.open('xb') as f:
        for i, (start, size) in enumerate(parts):
            struct.pack_into('<B3xII', mbr, 450 + i * 16, 0x83,
                             start * MIB // sector, size * MIB // sector)
        f.write(mbr)
        for start, size in parts:
            f.seek(start * MIB - 1)
            f.write(b'G')
            for _ in range(min(size, 32)):
                f.write(b'\xa5' * MIB)
            f.seek((start + size) * MIB)
            f.write(b'G')
        f.truncate(total_bytes)
    return parts


def mbr_partition_bytes(path, sector, start, size, total):
    mbr = bytearray(512)
    mbr[510:] = b'\x55\xaa'
    struct.pack_into('<B3xII', mbr, 450, 0x83, start // sector, size // sector)
    with path.open('xb') as f:
        f.write(mbr)
        f.seek(start - 1)
        f.write(b'G')
        f.write(b'\xa5' * min(size, 32 * MIB))
        f.seek(start + size)
        f.write(b'G')
        f.truncate(total)
    return start, size


def gpt_partition_bytes(path, sector, start, size, total):
    with path.open('w+b') as stream:
        stream.truncate(total)
    script = (f'label: gpt\nunit: sectors\n\n'
              f'{start // sector},{size // sector},linux\n')
    run('sfdisk', '--quiet', '--sector-size', str(sector), path,
        input=script, text=True)
    with path.open('r+b') as f:
        f.seek(start - 1)
        f.write(b'G')
        f.seek(start)
        f.write(b'\xa5' * min(size, 32 * MIB))
        f.seek(start + size - 10)
        f.write(b'last guard')
    return start, size


def disk(path, sector):
    # Leave guard bytes before and after each partition. Reformat dirty media.
    return mbr_disk(path, sector, [(1, 192), (194, 4), (199, 64), (264, 64)],
                    329 * MIB)


def single_partition(path, sector, size_bytes, start_bytes=MIB):
    return mbr_partition_bytes(path, sector, start_bytes, size_bytes,
                               start_bytes + size_bytes + MIB)


def range_arg(part):
    return f'{part[0] * MIB}:{part[1] * MIB}'


def range_bytes(part):
    return f'{part[0]}:{part[1]}'


def guest(directory, path, sector, commands, timeout=180):
    accel = subprocess.check_output([Path(__file__).with_name('qemu-accel.sh'), QEMU],
                                    text=True).strip()
    machine = [QEMU, '-machine', 'virt,virtualization=off', '-accel', accel,
               '-cpu', 'host' if accel == 'kvm' else 'cortex-a710',
               '-smp', '2', '-m', '512', '-display', 'none',
               '-monitor', 'none', '-no-reboot', '-device', 'virtio-rng-pci',
               '-drive', f'if=none,id=d,format=raw,file={path}',
               '-device', f'virtio-blk-pci,drive=d,logical_block_size={sector},physical_block_size={sector}']
    dtb = directory / 'virt.dtb'
    qemu_dtb.dump(machine, dtb)
    args = machine + ['-dtb', dtb, '-kernel', OUTPUT / 'kernel.kern',
                      '-initrd', OUTPUT / 'test-initramfs.cpio', '-serial', 'stdio',
                      '-append', 'rdinit=/bin/sh loglevel=4 usb_gadget_functions=adb']
    failures = []
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as vm:
        data = bytearray()
        def receive(pattern):
            nonlocal data
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                if select.select([vm.stdout], [], [], 1)[0]:
                    chunk = os.read(vm.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    data.extend(chunk)
                    match = re.search(pattern, data)
                    if match:
                        output = bytes(data[:match.start()])
                        data = data[match.end():]
                        return match, output
            raise RuntimeError(f'guest missing {pattern!r}: {bytes(data[-1500:])!r}')

        try:
            receive(rb'# ')
            vm.stdin.write(
                b"mkdir -p /sys /proc; "
                b"mount -t sysfs sysfs /sys >/dev/null 2>&1 || true; "
                b"mount -t proc proc /proc >/dev/null 2>&1 || true; "
                b"printf '\\nMKFS_SETUP_OK\\n'\n")
            vm.stdin.flush()
            receive(rb'MKFS_SETUP_OK\r?\n')
            for cmd, expected in commands:
                vm.stdin.write((cmd + " 2>&1; printf '\\nMKFS_STATUS_%s\\n' $?\n").encode())
                vm.stdin.flush()
                match, output = receive(rb'MKFS_STATUS_(\d+)\r?\n')
                status = int(match[1])
                print(f'{sector}: {cmd} => {status} (expected {expected})', flush=True)
                if status != expected:
                    print(output[-1000:].decode(errors='replace'), flush=True)
                    failures.append(cmd)
            vm.stdin.write(b'poweroff -f\n')
            vm.stdin.flush()
            vm.wait(45)
        finally:
            if vm.poll() is None:
                vm.terminate()
    if failures:
        raise RuntimeError(f'guest commands failed: {failures}')


@contextlib.contextmanager
def loop_bytes(path, sector, start, size):
    dev = run('sudo', '-n', 'losetup', '--find', '--show', '--sector-size', str(sector),
              '--offset', str(start), '--sizelimit', str(size), path,
              capture_output=True, text=True).stdout.strip()
    try:
        yield dev
    finally:
        run('sudo', '-n', 'losetup', '-d', dev)


@contextlib.contextmanager
def loop(path, sector, part):
    with loop_bytes(path, sector, part[0] * MIB, part[1] * MIB) as dev:
        yield dev


def check_partition(dev, kind, mountpoint, grow=False):
    checks = {'ext4': ['e2fsck', '-fn'], 'exfat': ['fsck.exfat', '-n'],
              'f2fs': ['fsck.f2fs', '--dry-run', '-f']}
    run('sudo', '-n', *checks[kind], dev)
    run('sudo', '-n', 'mount', '-t', kind, '-o', 'rw', dev, mountpoint)
    try:
        file = mountpoint / 'mkfs-probe'
        if grow:
            assert file.read_bytes() == b'linux-write\n'
        run('sudo', '-n', 'tee', file, input=b'linux-write\n', stdout=subprocess.DEVNULL)
        assert file.read_bytes() == b'linux-write\n'
        if kind == 'exfat':
            unicode_name = mountpoint / 'caf\u00e9-\u03c9'
            run('sudo', '-n', 'tee', unicode_name, input=b'casefold\n',
                stdout=subprocess.DEVNULL)
            assert (mountpoint / 'CAF\u00c9-\u03a9').read_bytes() == b'casefold\n'
    finally:
        run('sudo', '-n', 'umount', mountpoint)
    run('sudo', '-n', *checks[kind], dev)


def test(directory, sector):
    path = directory / 'virtio.img'
    parts = disk(path, sector)
    commands = []
    ranges = [range_arg(part) for part in parts]
    for i, kind in enumerate(('ext4', 'exfat', 'f2fs'), 1):
        tool = os.environ.get('MKFS_TEST_TOOL', 'ktools') + ' mkfs.' + kind
        size = ' 16384' if kind == 'ext4' else ''
        commands += [(f'{tool} --bad /dev/vda{i}', 1),
                     (f'{tool} --range {ranges[0]} /dev/vda4', 1),
                     (f'{tool} --range {ranges[0]} /dev/vda', 1),
                     (f'{tool} --range {ranges[i - 1]} /dev/vda{i}{size}', 0)]
    tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
    commands += [(f'{tool} resize.ext4 --range {ranges[0]} /dev/vda4', 1)]
    guest(directory, path, sector, commands)
    with path.open('rb') as image:
        image.seek(parts[0][0] * MIB + 1024)
        superblock = image.read(1024)
        assert struct.unpack_from('<I', superblock, 4)[0] == 16384
        assert struct.unpack_from('<III', superblock, 92) == (0x2c, 0xc2, 0x56b)
    mountpoint = directory / 'mount'
    mountpoint.mkdir()
    for i, kind in enumerate(('ext4', 'exfat', 'f2fs')):
        with loop(path, sector, parts[i]) as dev:
            check_partition(dev, kind, mountpoint)
    guest(directory, path, sector,
          [('mkdir -p /tmp/mkfs-mount && mount -t ext4 /dev/vda1 /tmp/mkfs-mount && '
            f'{{ {tool} mkfs.ext4 --range {ranges[0]} /dev/vda1; s=$?; '
            'umount /tmp/mkfs-mount; [ $s -ne 0 ]; }', 0),
           (f'{tool} resize.ext4 --range {ranges[0]} /dev/vda1', 0),
           (f'{tool} resize.ext4 --range {ranges[0]} /dev/vda1', 0)])
    with loop(path, sector, parts[0]) as dev:
        check_partition(dev, 'ext4', mountpoint, grow=True)
    with path.open('rb') as f:
        f.seek(MIB + 1024 + 4)
        assert struct.unpack('<I', f.read(4))[0] == parts[0][1] * MIB // 4096
        for start, size in parts:
            for pos in (start * MIB - 1, (start + size) * MIB):
                f.seek(pos)
                assert f.read(1) == b'G'
        f.seek(parts[3][0] * MIB)
        assert f.read(MIB) == b'\xa5' * MIB


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sector', type=int, choices=(512, 4096), action='append')
    args = parser.parse_args()
    for sector in args.sector or [512, 4096]:
        with tempfile.TemporaryDirectory(prefix='mkfs-', dir=OUTPUT) as directory:
            test(Path(directory), sector)
