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
initial_blocks = 4096
cases = (
    ('reserved-gdt', 'resize_inode,^meta_bg,^orphan_file,^metadata_csum_seed', 69632, 0),
    ('within-gdt', '^resize_inode,^meta_bg,^orphan_file,^metadata_csum_seed', 8192, 0),
    ('without-reservation', '^resize_inode,^meta_bg,^orphan_file,^metadata_csum_seed', 69632, 1),
    ('meta-bg', 'meta_bg,^resize_inode,^orphan_file,^metadata_csum_seed', 69632, 0),
)
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--case', choices=[case[0] for case in cases], action='append')
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix='mkfs-grow-', dir=test_mkfs.OUTPUT) as temporary:
    root = Path(temporary)
    payload = root / 'payload'
    payload.write_bytes(b'offline growth preserves this file\n')
    for name, features, final_blocks, expected in cases:
        if args.case and name not in args.case:
            continue
        directory = root / name
        directory.mkdir()
        image = directory / 'disk.img'
        with image.open('wb') as stream:
            stream.truncate(initial_blocks * block_size)
        mkfs_args = ['mke2fs', '-q', '-F', '-t', 'ext4', '-b', str(block_size),
                     '-g', '1024', '-O', features]
        if name == 'reserved-gdt':
            mkfs_args += ['-E', f'resize={final_blocks}']
        subprocess.run(mkfs_args + [image], check=True)
        subprocess.run(['debugfs', '-w', '-R', f'write {payload} /probe', image],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(['e2fsck', '-fn', image], check=True, stdout=subprocess.DEVNULL)
        original_hash = hashlib.sha256(image.read_bytes()).digest() if expected else None
        with image.open('r+b') as stream:
            stream.truncate(final_blocks * block_size)
        test_mkfs.guest(directory, image, 512, [('ktools resize.ext4 /dev/vda', expected)])
        with image.open('rb') as stream:
            stream.seek(1024 + 4)
            actual_blocks = struct.unpack('<I', stream.read(4))[0]
        assert actual_blocks == (initial_blocks if expected else final_blocks), name
        if expected:
            with image.open('rb') as stream:
                assert hashlib.sha256(stream.read(initial_blocks * block_size)).digest() == original_hash, name
        subprocess.run(['e2fsck', '-fn', image], check=True, stdout=subprocess.DEVNULL)
        dumped = directory / 'dumped'
        subprocess.run(['debugfs', '-R', f'dump /probe {dumped}', image],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert dumped.read_bytes() == payload.read_bytes(), name
        print(f'{name}: fsck and data preservation passed', flush=True)
