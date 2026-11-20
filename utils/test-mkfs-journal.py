#!/usr/bin/env python3
"""Exercise journal replay on an ext4 image produced by libmkfs."""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--sector', choices=(512, 4096), type=int, default=512)
args = parser.parse_args()

with tempfile.TemporaryDirectory(prefix='mkfs-journal-', dir=test_mkfs.OUTPUT) as temporary:
    directory = Path(temporary)
    image = directory / 'disk.img'
    payload = directory / 'payload'
    payload.write_text('journal-replay\n')
    with image.open('wb') as stream:
        stream.truncate(64 * test_mkfs.MIB)
    test_mkfs.guest(directory, image, args.sector,
                    [('mkfs-format-selftest /dev/vda api-autoinstall', 0)])
    subprocess.run(['e2fsck', '-fn', image], check=True)
    subprocess.run(['python3', Path(__file__).with_name('ext-crash-image.py'),
                    image, payload], check=True)
    test_mkfs.guest(directory, image, args.sector,
                    [('mkdir -p /tmp/mkfs-replay && '
                      'mount -t ext4 -o rw,data=ordered /dev/vda /tmp/mkfs-replay && '
                      '[ "$(cat /tmp/mkfs-replay/crash.txt)" = journal-replay ] && '
                      'umount /tmp/mkfs-replay', 0)])
    subprocess.run(['e2fsck', '-fn', image], check=True)
    recovered = directory / 'recovered'
    subprocess.run(['debugfs', '-R', f'dump /crash.txt {recovered}', image], check=True)
    assert recovered.read_bytes() == payload.read_bytes()
    print(f'{args.sector}: journal replay and recovered data verified', flush=True)
