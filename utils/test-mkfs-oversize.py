#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject oversized filesystems before modifying the block device."""
import importlib.util
import os
from pathlib import Path
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path('utils/test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
size = 140 * 1024 ** 4
for sector in (512, 4096):
    with tempfile.TemporaryDirectory(prefix='mkfs-oversize-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        start = test_mkfs.MIB
        test_mkfs.gpt_partition_bytes(image, sector, start, size,
                                      start + size + test_mkfs.MIB)
        allocated = image.stat().st_blocks
        commands = []
        for filesystem in ('ext4', 'exfat', 'f2fs'):
            commands.append((f'output=$({tool} mkfs.{filesystem} --range '
                             f'{start}:{size} /dev/vda1 2>&1); '
                             'status=$?; [ "$status" -eq 1 ] && '
                             'printf "%s" "$output" | grep -qi "file too large"', 0))
        test_mkfs.guest(directory, image, sector, commands)
        with image.open('rb') as stream:
            stream.seek(start)
            assert stream.read(1) == b'\xa5'
            stream.seek(start + size - 10)
            assert stream.read(10) == b'last guard'
            stream.seek(start - 1)
            assert stream.read(1) == b'G'
        assert image.stat().st_blocks == allocated
        print(f'{sector}: oversized devices rejected without touching guards', flush=True)
