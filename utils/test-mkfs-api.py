#!/usr/bin/env python3
"""Exercise the public formatter API and its exFAT and f2fs callers."""
import argparse
import importlib.util
import os
from pathlib import Path
import struct
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--sector', type=int, choices=(512, 4096), action='append')
args = parser.parse_args()
tool = os.environ.get('MKFS_TEST_TOOL', 'ktools')
selftest = os.environ.get('MKFS_API_TEST', 'mkfs-api-selftest')


def check_exfat_image(path, offset, sector):
    with path.open('rb') as image:
        image.seek(offset)
        regions = image.read(24 * sector)
        boot = regions[:sector]
        assert regions[:12 * sector] == regions[12 * sector:]
        checksum = 0
        for index, byte in enumerate(regions[:11 * sector]):
            if index not in (106, 107, 112):
                checksum = ((checksum >> 1) | (checksum << 31)) + byte
                checksum &= 0xffffffff
        assert regions[11 * sector:12 * sector] == struct.pack('<I', checksum) * (sector // 4)
        cluster = sector << boot[109]
        heap = offset + struct.unpack_from('<I', boot, 88)[0] * sector
        root = struct.unpack_from('<I', boot, 96)[0]
        image.seek(heap + (root - 2) * cluster)
        entries = image.read(cluster)
        entry = next(entries[pos:pos + 32] for pos in range(0, len(entries), 32)
                     if entries[pos] == 0x82)
        table_sum = struct.unpack_from('<I', entry, 4)[0]
        start = struct.unpack_from('<I', entry, 20)[0]
        length = struct.unpack_from('<Q', entry, 24)[0]
        image.seek(heap + (start - 2) * cluster)
        table = image.read(length)
        checksum = 0
        for byte in table:
            checksum = (((checksum >> 1) | (checksum << 31)) + byte) & 0xffffffff
        assert checksum == table_sum == 0xe619d30d
        assert length == 5836
        print(f'{sector}: standard exFAT upcase table and boot checksums verified', flush=True)

for sector in args.sector or [512, 4096]:
    with tempfile.TemporaryDirectory(prefix='mkfs-api-', dir=test_mkfs.OUTPUT) as temporary:
        directory = Path(temporary)
        image = directory / 'disk.img'
        parts = test_mkfs.disk(image, sector)
        ranges = [test_mkfs.range_arg(part) for part in parts]
        commands = [(f'{selftest} /dev/vda2', 0),
                    (f'{tool} mkfs.exfat --range {ranges[1]} /dev/vda2', 0),
                    (f'{tool} mkfs.f2fs --range {ranges[2]} /dev/vda3', 0)]
        test_mkfs.guest(directory, image, sector, commands)
        check_exfat_image(image, parts[1][0] * test_mkfs.MIB, sector)
        mountpoint = directory / 'mount'
        mountpoint.mkdir()
        for index, kind in ((1, 'exfat'), (2, 'f2fs')):
            with test_mkfs.loop(image, sector, parts[index]) as device:
                test_mkfs.check_partition(device, kind, mountpoint)
