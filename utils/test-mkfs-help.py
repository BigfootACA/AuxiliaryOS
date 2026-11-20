#!/usr/bin/env python3
"""Check formatter help handling in an AuxiliaryOS guest."""
import importlib.util
import os
from pathlib import Path
import tempfile

spec = importlib.util.spec_from_file_location('test_mkfs', Path(__file__).with_name('test-mkfs.py'))
test_mkfs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_mkfs)

commands = []
tool = os.environ.get('MKFS_HELP_TOOL', 'ktools')
for name in ('mkfs.ext4', 'mkfs.exfat', 'mkfs.f2fs', 'resize.ext4'):
    commands.extend([
        (f'{tool} {name} --help', 0),
        (f'{tool} {name} ignored-operand --help', 0),
        (f'{tool} {name} --bad ignored-operand --help', 0),
        (f'{tool} {name} -- --help', 1),
        (f'{tool} {name} ignored-operand -- --help', 1),
    ])

with tempfile.TemporaryDirectory(prefix='mkfs-help-', dir=test_mkfs.OUTPUT) as directory:
    directory = Path(directory)
    image = directory / 'disk.img'
    with image.open('wb') as stream:
        stream.truncate(test_mkfs.MIB)
    test_mkfs.guest(directory, image, 512, commands)
