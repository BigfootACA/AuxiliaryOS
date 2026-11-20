#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the F2FS NAT bitmap limit without writing to oversized devices."""
import importlib.util
import os
from pathlib import Path
import struct
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path('utils/test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
limit = 56298045440
block = 4096
for sector in (512, 4096):
    with tempfile.TemporaryDirectory(prefix='mkfs-f2fs-limit-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        with image.open('wb') as stream:
            stream.write(b'first guard')
            stream.seek(limit + block - 10)
            stream.write(b'last guard')
        with image.open('rb') as stream:
            first = stream.read(block)
            stream.seek(limit)
            last = stream.read(block)
        allocated = image.stat().st_blocks
        command = (f'output=$({tool} mkfs.f2fs /dev/vda 2>&1); status=$?; '
                   '[ "$status" -eq 1 ] && printf "%s" "$output" | grep -qi "file too large"')
        test_mkfs.guest(directory, image, sector, [(command, 0)])
        with image.open('rb') as stream:
            assert stream.read(block) == first
            stream.seek(limit)
            assert stream.read(block) == last
        assert image.stat().st_blocks == allocated
        print(f'{sector}: oversized NAT rejected with guards intact', flush=True)
        with image.open('r+b') as stream:
            stream.truncate(limit)
        test_mkfs.guest(directory, image, sector, [(f'{tool} mkfs.f2fs /dev/vda', 0)],
                        timeout=5400)
        with image.open('rb') as stream:
            stream.seek(1024)
            superblock = stream.read(96)
            nat_segments = struct.unpack_from('<I', superblock, 60)[0] // 2
            assert nat_segments * 455 * 512 >= limit // 4096
        test_mkfs.run('fsck.f2fs', '--dry-run', '-f', image)
        print(f'{sector}: maximum supported NAT layout passes fsck.f2fs', flush=True)
