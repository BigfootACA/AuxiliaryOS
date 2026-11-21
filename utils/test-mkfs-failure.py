#!/usr/bin/env python3
"""Inject formatter write/flush failures and verify the target is invalidated."""
import importlib.util
import os
from pathlib import Path
import struct
import tempfile

spec = importlib.util.spec_from_file_location(
    'test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
start = test_mkfs.MIB
size = 64 * test_mkfs.MIB


def blkdebug(directory, mode):
    path = directory / f'{mode}.conf'
    if mode.startswith('write'):
        rule = ('[inject-error]\nevent = "write_aio"\n'
                'errno = "5"' + ('\nonce = "on"\n' if mode == 'write-once' else '\n'))
    else:
        rule = ('[inject-error]\nevent = "flush_to_disk"\n'
                'errno = "5"' + ('\nonce = "on"\n' if mode == 'flush-once' else '\n'))
    path.write_text(rule)
    return path


def invalid_magic(filesystem, image):
    with image.open('rb') as stream:
        if filesystem == 'ext4':
            stream.seek(start + 1024 + 56)
            return stream.read(2) != b'\x53\xef'
        if filesystem == 'exfat':
            stream.seek(start + 3)
            return stream.read(8) != b'EXFAT   '
        stream.seek(start + 1024)
        return stream.read(4) != struct.pack('<I', 0xf2f52010)


for sector in (512, 4096):
    for filesystem in ('ext4', 'exfat', 'f2fs'):
        for mode in ('write-once', 'flush-once'):
            with tempfile.TemporaryDirectory(
                    prefix=f'mkfs-{filesystem}-{mode}-', dir=test_mkfs.OUTPUT) as temporary:
                directory = Path(temporary)
                image = directory / 'disk.img'
                test_mkfs.mbr_partition_bytes(
                    image, sector, start, size, start + size + test_mkfs.MIB)
                control = blkdebug(directory, mode)
                drive = f'blkdebug:{control}:{image}'
                command = (f'{tool} mkfs.{filesystem} --range '
                           f'{start}:{size} /dev/vda1')
                test_mkfs.guest(directory, drive, sector, [(command, 1)])
                assert invalid_magic(filesystem, image), (filesystem, mode, sector)
                with image.open('rb') as stream:
                    stream.seek(start - 1)
                    assert stream.read(1) == b'G'
                    stream.seek(start + size)
                    assert stream.read(1) == b'G'
                print(f'{sector}: {filesystem} {mode} failure left no mountable magic',
                      flush=True)
        for mode in ('write-persistent', 'flush-persistent'):
            with tempfile.TemporaryDirectory(
                    prefix=f'mkfs-{filesystem}-{mode}-', dir=test_mkfs.OUTPUT) as temporary:
                directory = Path(temporary)
                image = directory / 'disk.img'
                test_mkfs.mbr_partition_bytes(
                    image, sector, start, size, start + size + test_mkfs.MIB)
                control = blkdebug(directory, mode)
                drive = f'blkdebug:{control}:{image}'
                command = (
                    f'out=$({tool} mkfs.{filesystem} --range '
                    f'{start}:{size} /dev/vda1 2>&1); rc=$?; '
                    'printf "%s\\n" "$out"; [ "$rc" -eq 1 ] && '
                    'printf "%s" "$out" | grep -Eqi "cleanup|needs cleaning"')
                test_mkfs.guest(directory, drive, sector, [(command, 0)])
                print(f'{sector}: {filesystem} {mode} fails closed', flush=True)
