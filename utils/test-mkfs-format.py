#!/usr/bin/env python3
"""Validate native ext4 formatter profiles on a virtio block device."""
import argparse
import hashlib
import importlib.util
from pathlib import Path
import struct
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

profiles = {
    'autoinstall': (0x34, 0x2c2, 0x46b),
    'android-stock': (0x2c, 0x42, 0x17b),
    'android-metadata-csum': (0x2c, 0xc2, 0x56b),
}
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--profile', choices=profiles, action='append')
parser.add_argument('--sector', choices=(512, 4096), type=int, default=512)
parser.add_argument('--size-mib', type=int, default=64)
parser.add_argument('--grow-mib', type=int)
parser.add_argument('--api', action='store_true')
parser.add_argument('--cli-tool', default='ktools')
parser.add_argument('--tool', default='mkfs-format-selftest')
args = parser.parse_args()

for profile in args.profile or profiles:
    with tempfile.TemporaryDirectory(prefix='mkfs-format-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        start = test_mkfs.MIB
        part = test_mkfs.mbr_partition_bytes(
            image, args.sector, start, args.size_mib * test_mkfs.MIB,
            start + args.size_mib * test_mkfs.MIB + test_mkfs.MIB)
        test_mkfs.guest(directory, image, args.sector,
                        [(f'{args.tool} /dev/vda1 {"api-" if args.api else ""}{profile}', 0)])
        with image.open('rb') as stream:
            stream.seek(start + 1024 + 92)
            assert struct.unpack('<III', stream.read(12)) == profiles[profile]
            stream.seek(start + 1024 + 206)
            reserved_gdt, = struct.unpack('<H', stream.read(2))
            blocks = args.size_mib * test_mkfs.MIB // 4096
            groups = (blocks + 32767) // 32768
            max_blocks = min(0xffffffff, blocks * 1024)
            reserved_groups = (max_blocks + 32767) // 32768
            expected_gdt = min(1024, (reserved_groups + 63) // 64 - (groups + 63) // 64)
            assert reserved_gdt == (expected_gdt if profile == 'autoinstall' else 0), profile
        mountpoint = directory / 'mount'
        mountpoint.mkdir()
        with test_mkfs.loop_bytes(image, args.sector, part[0], part[1]) as device:
            test_mkfs.check_partition(device, 'ext4', mountpoint)
        print(f'{profile}: host fsck and writable mount passed', flush=True)
        if args.grow_mib:
            assert args.grow_mib > args.size_mib
            with image.open('r+b') as stream:
                stream.truncate(start + args.grow_mib * test_mkfs.MIB + test_mkfs.MIB)
                stream.seek(458)
                stream.write(struct.pack('<I', args.grow_mib * test_mkfs.MIB // args.sector))
            test_mkfs.guest(directory, image, args.sector,
                            [(f'{args.cli_tool} resize.ext4 --range '
                              f'{start}:{args.grow_mib * test_mkfs.MIB} /dev/vda1', 0)])
            with test_mkfs.loop_bytes(image, args.sector, start,
                                      args.grow_mib * test_mkfs.MIB) as device:
                test_mkfs.check_partition(device, 'ext4', mountpoint, grow=True)
            print(f'{profile}: grow preserved host-written data', flush=True)

with tempfile.TemporaryDirectory(prefix='mkfs-format-small-', dir=test_mkfs.OUTPUT) as temporary:
    directory = Path(temporary)
    image = directory / 'disk.img'
    start = test_mkfs.MIB
    test_mkfs.mbr_partition_bytes(image, args.sector, start, 4 * test_mkfs.MIB,
                                  start + 5 * test_mkfs.MIB)
    before = hashlib.sha256(image.read_bytes()).digest()
    test_mkfs.guest(directory, image, args.sector,
                    [(f'{args.tool} /dev/vda1 {"api-" if args.api else ""}autoinstall', 1)])
    assert hashlib.sha256(image.read_bytes()).digest() == before
    print('small device: rejected without modification', flush=True)
