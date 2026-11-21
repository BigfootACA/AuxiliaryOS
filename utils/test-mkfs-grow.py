#!/usr/bin/env python3
"""Exercise offline ext4 growth using independently created filesystems."""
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

block_size = 4096
cases = (
    ('reserved-gdt', 'resize_inode,^ext_attr,^orphan_file,^metadata_csum_seed', 4096, 69632, 0),
    ('stock-within-gdt', '^resize_inode,^flex_bg,^64bit,^metadata_csum,uninit_bg,quota,^orphan_file,^metadata_csum_seed', 4096, 8192, 0),
    ('csum-within-gdt', '^resize_inode,^flex_bg,quota,^orphan_file,^metadata_csum_seed', 3584, 8192, 0),
    ('stock-cross-gdt', '^resize_inode,^flex_bg,^64bit,^metadata_csum,uninit_bg,quota,^orphan_file,^metadata_csum_seed', 4096, 132096, 1),
    ('csum-cross-gdt', '^resize_inode,^flex_bg,quota,^orphan_file,^metadata_csum_seed', 4096, 66560, 1),
    ('meta-bg', 'meta_bg,^resize_inode,^orphan_file,^metadata_csum_seed', 4096, 69632, 1),
    ('other-features', '^resize_inode,^orphan_file,^metadata_csum_seed', 4096, 8192, 1),
)
profile_features = {
    'reserved-gdt': (0x34, 0x2c2, 0x46b),
    'stock-within-gdt': (0x2c, 0x42, 0x17b),
    'stock-cross-gdt': (0x2c, 0x42, 0x17b),
    'csum-within-gdt': (0x2c, 0xc2, 0x56b),
    'csum-cross-gdt': (0x2c, 0xc2, 0x56b),
}
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--case', choices=[case[0] for case in cases], action='append')
parser.add_argument('--sector', type=int, choices=(512, 4096), default=512)
parser.add_argument('--cli-tool', default='ktools')
parser.add_argument('--api-tool')
tools = parser.add_mutually_exclusive_group()
tools.add_argument('--geometry-tool')
tools.add_argument('--grow-tool')
tools.add_argument('--api-grow-tool')
tools.add_argument('--api-reject-tool')
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix='mkfs-grow-', dir=test_mkfs.OUTPUT) as temporary:
    root = Path(temporary)
    payload = root / 'payload'
    payload.write_bytes(b'offline growth preserves this file\n')
    for name, features, initial_blocks, final_blocks, expected in cases:
        if args.case and name not in args.case:
            continue
        directory = root / name
        directory.mkdir()
        image = directory / 'disk.img'
        inner = directory / 'ext4.img'
        with inner.open('wb') as stream:
            stream.truncate(initial_blocks * block_size)
        mkfs_args = ['mke2fs', '-q', '-F', '-t', 'ext4', '-b', str(block_size),
                     '-g', '1024', '-O', features]
        subprocess.run(mkfs_args + [inner], check=True)
        with inner.open('rb') as stream:
            stream.seek(1024 + 92)
            actual_features = struct.unpack('<III', stream.read(12))
        if name in profile_features:
            assert actual_features == profile_features[name], (name, actual_features)
        else:
            assert actual_features not in profile_features.values(), (name, actual_features)
        subprocess.run(['debugfs', '-w', '-R', f'write {payload} /probe', inner],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if name.startswith(('stock-', 'csum-')):
            repaired = subprocess.run(['e2fsck', '-fy', inner], stdout=subprocess.DEVNULL)
            assert repaired.returncode in (0, 1), (name, repaired.returncode)
        subprocess.run(['e2fsck', '-fn', inner], check=True, stdout=subprocess.DEVNULL)
        preserve = expected or args.geometry_tool or args.api_reject_tool
        original_hash = hashlib.sha256(inner.read_bytes()).digest() if preserve else None
        start = test_mkfs.MIB
        test_mkfs.mbr_partition_bytes(image, args.sector, start,
                                      final_blocks * block_size,
                                      start + final_blocks * block_size + test_mkfs.MIB)
        with image.open('r+b') as stream:
            stream.seek(start)
            stream.write(inner.read_bytes())
        range_arg = f'{start}:{final_blocks * block_size}'
        if args.api_reject_tool:
            if expected:
                raise ValueError('api-reject-tool requires a supported profile case')
            test_mkfs.guest(directory, image, args.sector,
                            [(f'{args.api_reject_tool} /dev/vda1 api-reject', 0)])
        elif args.geometry_tool or args.grow_tool or args.api_grow_tool:
            support = 'unsupported' if expected else 'supported'
            tool = args.geometry_tool or args.grow_tool or args.api_grow_tool
            operation = 'api-grow-' if args.api_grow_tool else ('grow-' if args.grow_tool else '')
            command = f'{tool} /dev/vda1 {operation}{support}'
            test_mkfs.guest(directory, image, args.sector, [(command, 0)])
        else:
            commands = []
            if args.api_tool and not expected:
                commands.append((f'{args.api_tool} /dev/vda1 api-reject', 0))
            commands.append((f'{args.cli_tool} resize.ext4 --range {range_arg} '
                             '/dev/vda1', expected))
            test_mkfs.guest(directory, image, args.sector, commands)
        with image.open('rb') as stream:
            stream.seek(start)
            with inner.open('wb') as target:
                target.write(stream.read(final_blocks * block_size))
        with inner.open('rb') as stream:
            stream.seek(1024 + 4)
            actual_blocks = struct.unpack('<I', stream.read(4))[0]
        assert actual_blocks == (initial_blocks if preserve else final_blocks), name
        if preserve:
            with inner.open('rb') as stream:
                assert hashlib.sha256(stream.read(initial_blocks * block_size)).digest() == original_hash, name
        subprocess.run(['e2fsck', '-fn', inner], check=True, stdout=subprocess.DEVNULL)
        dumped = directory / 'dumped'
        subprocess.run(['debugfs', '-R', f'dump /probe {dumped}', inner],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert dumped.read_bytes() == payload.read_bytes(), name
        if not preserve:
            mountpoint = directory / 'mount'
            mountpoint.mkdir()
            with test_mkfs.loop_bytes(image, args.sector, start,
                                      final_blocks * block_size) as device:
                test_mkfs.check_partition(device, 'ext4', mountpoint)
        print(f'{name}: fsck and data preservation passed', flush=True)
