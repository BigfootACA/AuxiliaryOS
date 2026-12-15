#!/usr/bin/env python3
"""Validate native ext4 formatter profiles on a virtio block device."""
import argparse
import hashlib
import importlib.util
import json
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
            stream.seek(start + 1024 + 32)
            blocks_per_group, = struct.unpack('<I', stream.read(4))
            assert blocks_per_group and blocks_per_group % 8 == 0 and blocks_per_group <= 32768
            stream.seek(start + 1024 + 206)
            reserved_gdt, = struct.unpack('<H', stream.read(2))
            stream.seek(start + 1024 + 44)
            mtime, wtime = struct.unpack('<II', stream.read(8))
            stream.seek(start + 1024 + 0x108)
            mkfs_time, = struct.unpack('<I', stream.read(4))
            assert mtime == 0 and wtime and wtime == mkfs_time
            blocks = args.size_mib * test_mkfs.MIB // 4096
            groups = (blocks + blocks_per_group - 1) // blocks_per_group
            max_blocks = min(0xffffffff, blocks * 1024)
            reserved_groups = (max_blocks + blocks_per_group - 1) // blocks_per_group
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


def test_block_list_paging(args):
    with tempfile.TemporaryDirectory(prefix='mkfs-block-pages-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        sector = args.sector
        count = 80
        start = test_mkfs.MIB // sector
        part_sectors = 16 * test_mkfs.MIB // sector
        total = (start + count * part_sectors + test_mkfs.MIB // sector) * sector
        with image.open('w+b') as stream:
            stream.truncate(total)
        script = 'label: gpt\nunit: sectors\n\n' + ''.join(
            f'{start + index * part_sectors},{part_sectors},linux\n'
            for index in range(count))
        subprocess.run(['sfdisk', '--quiet', '--sector-size', str(sector), str(image)],
                       input=script, text=True, check=True)
        table = json.loads(subprocess.run(['sfdisk', '--json', '--sector-size', str(sector), str(image)], check=True,
                                          capture_output=True, text=True).stdout)
        target = table['partitiontable']['partitions'][count - 1]
        target_start = int(target['start']) * sector
        target_size = int(target['size']) * sector
        test_mkfs.guest(directory, image, sector,
                        [(f'{args.tool} /dev/vda{count} api-autoinstall', 0)])
        with image.open('rb') as stream:
            stream.seek(target_start + 1024 + 56)
            assert stream.read(2) == b'\x53\xef'
        mountpoint = directory / 'mount'
        mountpoint.mkdir()
        with test_mkfs.loop_bytes(image, sector, target_start, target_size) as device:
            test_mkfs.check_partition(device, 'ext4', mountpoint)
        print(f'{count} partitions: target beyond first block-list page passed', flush=True)


def test_last_group_boundary(args):
    with tempfile.TemporaryDirectory(prefix='mkfs-boundary-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        align = test_mkfs.MIB
        boundary = 32769 * 4096
        full_group = 32768 * 4096
        parts = [
            (align, boundary),
            (align + boundary, boundary),
            (align + 2 * boundary, boundary),
            (align + 3 * boundary, full_group),
        ]
        total = parts[-1][0] + parts[-1][1] + align
        mbr = bytearray(512)
        mbr[510:] = b'\x55\xaa'
        for index, (start, size) in enumerate(parts):
            struct.pack_into('<B3xII', mbr, 450 + index * 16, 0x83,
                             start // args.sector, size // args.sector)
        with image.open('wb') as stream:
            stream.write(mbr)
            stream.truncate(total)
        names = ('autoinstall', 'android-stock', 'android-metadata-csum', 'autoinstall')
        commands = [(f'{args.tool} /dev/vda{index + 1} api-{name}', 0)
                    for index, name in enumerate(names)]
        test_mkfs.guest(directory, image, args.sector, commands)
        with image.open('rb') as stream:
            for index in range(3):
                stream.seek(parts[index][0] + 1024)
                superblock = stream.read(1024)
                blocks, = struct.unpack_from('<I', superblock, 4)
                blocks_per_group, = struct.unpack_from('<I', superblock, 32)
                assert blocks == 32769
                assert 0 < blocks_per_group < 32768 and blocks_per_group % 8 == 0
                assert struct.unpack_from('<III', superblock, 92) == profiles[names[index]]
            stream.seek(parts[3][0] + 1024)
            superblock = stream.read(1024)
            blocks, = struct.unpack_from('<I', superblock, 4)
            blocks_per_group, = struct.unpack_from('<I', superblock, 32)
            assert blocks == 32768 and blocks_per_group == 32768
            assert struct.unpack_from('<III', superblock, 92) == profiles['autoinstall']
        mountpoint = directory / 'mount'
        mountpoint.mkdir()
        for start, size in parts:
            with test_mkfs.loop_bytes(image, args.sector, start, size) as device:
                test_mkfs.check_partition(device, 'ext4', mountpoint)
        print('group boundary: adjusted partial group and exact full group passed', flush=True)


test_block_list_paging(args)
test_last_group_boundary(args)
