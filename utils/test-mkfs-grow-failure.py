#!/usr/bin/env python3
"""Inject ext4 grow write/flush failures and verify fail-closed cleanup."""
import importlib.util
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location(
    'test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
start = test_mkfs.MIB
initial = 32 * test_mkfs.MIB
final = 64 * test_mkfs.MIB
block = 4096
blocks_per_group = 1024
standard_initial = 64 * test_mkfs.MIB
standard_final = 256 * test_mkfs.MIB
standard_group = 32768
standard_markers = (12, 20, 28, 36)
payload = bytes(range(256)) * ((32 * test_mkfs.MIB) // 256)


def super_offsets():
    offsets = [1024]
    groups = final // (block * blocks_per_group)
    for group in range(1, groups):
        value = group
        while value % 3 == 0:
            value //= 3
        power3 = value == 1
        value = group
        while value % 5 == 0:
            value //= 5
        power5 = value == 1
        value = group
        while value % 7 == 0:
            value //= 7
        power7 = value == 1
        if group == 1 or power3 or power5 or power7:
            offsets.append(group * block * blocks_per_group)
    return offsets


def superblocks_with_magic(image):
    found = []
    with image.open('rb') as stream:
        for offset in super_offsets():
            stream.seek(start + offset + 56)
            if stream.read(2) == b'\x53\xef':
                found.append(offset)
    return found


def blkdebug(directory, mode, persistent):
    path = directory / f'{mode}.conf'
    event = 'write_aio' if mode == 'write' else 'flush_to_disk'
    rule = f'[inject-error]\nevent = "{event}"\nerrno = "5"\n'
    if not persistent:
        rule += 'once = "on"\n'
    path.write_text(rule)
    return path


def blkdebug_after_publish(directory):
    path = directory / 'published-flush.conf'
    path.write_text(
        '[inject-error]\n'
        'event = "flush_to_disk"\n'
        'state = "1"\n'
        'errno = "5"\n'
        'once = "on"\n'
        '\n'
        '[set-state]\n'
        'event = "flush_to_disk"\n'
        'state = "0"\n'
        'new_state = "1"\n')
    return path


def payload_extents(image):
    output = subprocess.run(
        ['debugfs', '-R', 'stat /payload.bin', str(image)],
        check=True, capture_output=True, text=True).stdout
    extents = []
    for match in re.finditer(r'\((\d+)-(\d+)\):(\d+)-(\d+)', output):
        logical_start, logical_end, physical_start, physical_end = \
            (int(value) for value in match.groups())
        extents.append((logical_start, logical_end,
                        physical_start, physical_end))
    return extents


def payload_block(extents, physical):
    for logical_start, logical_end, physical_start, physical_end in extents:
        if physical_start <= physical <= physical_end:
            return payload[(logical_start + physical - physical_start) * block:
                           (logical_start + physical - physical_start + 1) * block]
    raise AssertionError(f'payload block {physical} not allocated')


for sector in (512, 4096):
    for mode in ('write', 'flush'):
        for persistent in (False, True):
            with tempfile.TemporaryDirectory(
                    prefix=f'mkfs-grow-{mode}-', dir=test_mkfs.OUTPUT) as temporary:
                directory = Path(temporary)
                inner = directory / 'ext4.img'
                with inner.open('wb') as stream:
                    stream.truncate(initial)
                subprocess.run(
                    ['mke2fs', '-q', '-F', '-t', 'ext4', '-b', str(block),
                     '-g', str(blocks_per_group),
                     '-O', 'resize_inode,^ext_attr,^orphan_file,^metadata_csum_seed',
                     inner], check=True)
                image = directory / 'disk.img'
                test_mkfs.mbr_partition_bytes(
                    image, sector, start, final, start + final + test_mkfs.MIB)
                with image.open('r+b') as stream:
                    stream.seek(start)
                    stream.write(inner.read_bytes())
                old_superblocks = superblocks_with_magic(image)
                assert old_superblocks, (sector, old_superblocks)
                control = blkdebug(directory, mode, persistent)
                drive = f'blkdebug:{control}:{image}'
                resize = (f'{tool} resize.ext4 --range '
                          f'{start}:{final} /dev/vda1')
                if persistent:
                    command = (
                        f'out=$({resize} 2>&1); rc=$?; printf "%s\\n" "$out"; '
                        '[ "$rc" -eq 1 ]')
                    test_mkfs.guest(directory, drive, sector, [(command, 0)])
                else:
                    test_mkfs.guest(directory, drive, sector, [(resize, 1)])
                valid = superblocks_with_magic(image)
                # This compact fixture ends on a group boundary. The injected
                # write failure occurs while initializing a new group, before
                # old metadata changes. A persistent flush failure also fires
                # before the one-shot post-metadata sync failure point.
                expected = (old_superblocks
                            if mode == 'write' or persistent else [])
                assert valid == expected, (
                    sector, mode, persistent, expected, valid)
                if expected:
                    print(f'{sector}: grow {mode} failure preserves original '
                          'filesystem', flush=True)
                else:
                    print(f'{sector}: one-shot flush failure invalidates '
                          'superblocks', flush=True)

with tempfile.TemporaryDirectory(
        prefix='mkfs-grow-published-flush-', dir=test_mkfs.OUTPUT) as temporary:
    directory = Path(temporary)
    inner = directory / 'ext4.img'
    with inner.open('wb') as stream:
        stream.truncate(initial)
    subprocess.run(
        ['mke2fs', '-q', '-F', '-t', 'ext4', '-b', str(block),
         '-g', str(blocks_per_group),
         '-O', 'resize_inode,^ext_attr,^orphan_file,^metadata_csum_seed',
         inner], check=True)
    image = directory / 'disk.img'
    test_mkfs.mbr_partition_bytes(
        image, 512, start, final, start + final + test_mkfs.MIB)
    with image.open('r+b') as stream:
        stream.seek(start)
        stream.write(inner.read_bytes())
    control = blkdebug_after_publish(directory)
    drive = f'blkdebug:{control}:{image}'
    resize = (f'{tool} resize.ext4 --range '
              f'{start}:{final} /dev/vda1')
    test_mkfs.guest(directory, drive, 512, [(resize, 1)])
    valid = superblocks_with_magic(image)
    assert not valid, ('published compact grow failure left superblocks', valid)
    print('512: compact grow post-publication flush failure invalidates all superblocks',
          flush=True)

for sector in (512, 4096):
    for mode in ('write', 'flush'):
        with tempfile.TemporaryDirectory(
                prefix=f'mkfs-grow-standard-{mode}-',
                dir=test_mkfs.OUTPUT) as temporary:
            directory = Path(temporary)
            payload_directory = directory / 'payload'
            payload_directory.mkdir()
            (payload_directory / 'payload.bin').write_bytes(payload)
            inner = directory / 'ext4.img'
            with inner.open('wb') as stream:
                stream.truncate(standard_initial)
            subprocess.run(
                ['mke2fs', '-q', '-F', '-t', 'ext4', '-b', str(block),
                 '-g', str(standard_group),
                 '-d', str(payload_directory),
                 '-O', 'resize_inode,^ext_attr,^orphan_file,^metadata_csum_seed',
                 inner], check=True)
            extents = payload_extents(inner)
            image = directory / 'disk.img'
            test_mkfs.mbr_partition_bytes(
                image, sector, start, standard_final,
                start + standard_final + test_mkfs.MIB)
            with image.open('r+b') as stream:
                stream.seek(start)
                stream.write(inner.read_bytes())
            control = blkdebug(directory, mode, False)
            drive = f'blkdebug:{control}:{image}'
            resize = (f'{tool} resize.ext4 --range '
                      f'{start}:{standard_final} /dev/vda1')
            test_mkfs.guest(directory, drive, sector, [(resize, 1)])
            valid = superblocks_with_magic(image)
            assert not valid, (sector, mode, valid)
            with image.open('rb') as stream:
                for mib in standard_markers:
                    physical = mib * test_mkfs.MIB // block
                    stream.seek(start + physical * block)
                    actual = stream.read(block)
                    expected = payload_block(extents, physical)
                    assert actual == expected, \
                        (sector, mode, mib, physical,
                         actual[:16].hex(), expected[:16].hex())
            print(f'{sector}: standard 4K/32768 grow {mode} cleanup invalidates all superblocks',
                  flush=True)
