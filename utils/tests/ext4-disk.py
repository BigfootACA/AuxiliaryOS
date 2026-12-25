#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run the ext4-disk kernel selftest on mkfs.ext4 volumes, then e2fsck them."""
from pathlib import Path
import argparse
import subprocess
import sys

MIB = 1024 * 1024
# The selftest finds each by its name, which is the volume's label.
VOLUMES = (
    ('no-space', 12, ['-N', '1024', '-O', '^orphan_file,metadata_csum']),
    ('no-extent', 16, ['-N', '1024', '-O', '^orphan_file,metadata_csum']),
    ('policy', 16, ['-N', '1024', '-O', '^orphan_file,metadata_csum,encrypt']),
    ('no-journal', 16, ['-N', '1024', '-O', '^has_journal,^orphan_file,dir_index']),
    ('orphans', 48, ['-g', '256', '-N', '768', '-O',
                     '^orphan_file,^flex_bg,^resize_inode,metadata_csum']),
    ('retry-orphan', 16, ['-N', '1024', '-O', '^orphan_file,metadata_csum,quota']),
    ('retry-quota', 16, ['-N', '1024', '-O', '^orphan_file,metadata_csum,quota']),
)


def run(*command, **kwargs):
    return subprocess.run([str(part) for part in command], check=True, **kwargs)


def make_volume(directory, name, size, options):
    image = directory / f'{name}.img'
    with image.open('wb') as stream:
        stream.truncate(size * MIB)
    journal = [] if '^has_journal' in options[-1] else ['-J', 'size=4']
    tree = []
    if name == 'no-journal':
        indexed = directory / 'tree' / 'indexed'
        indexed.mkdir(parents=True, exist_ok=True)
        for index in range(400):
            (indexed / f'{index:04d}-{"n" * 40}').touch()
        tree = ['-d', directory / 'tree']
    run('mkfs.ext4', '-q', '-F', '-b', '4096', '-I', '256', '-m', '0',
        '-L', name, *journal, *options, *tree, image)
    if tree:
        # Only a rebuild gives a directory its index; it reports what it changed.
        subprocess.run(['e2fsck', '-fyD', str(image)], check=False,
                       stdout=subprocess.DEVNULL)
    run('e2fsck', '-fn', image, stdout=subprocess.DEVNULL)
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--qemu', default='qemu-system-aarch64')
    parser.add_argument('--accel', default='kvm')
    parser.add_argument('--cpu', default='host')
    parser.add_argument('--smp', default='2')
    parser.add_argument('--timeout', type=int, default=600)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    images = [make_volume(args.output, *volume) for volume in VOLUMES]
    log = args.output / 'boot.log'
    command = [args.qemu, '-machine', 'virt,virtualization=off',
               '-accel', args.accel, '-cpu', args.cpu, '-smp', args.smp,
               '-m', '512', '-display', 'none', '-no-reboot',
               '-kernel', args.kernel, '-serial', f'file:{log}', '-append',
               'loglevel=6 driver_selftest=ext4-disk kernel_only_test '
               'usb_gadget_functions=adb']
    for index, image in enumerate(images):
        command += ['-drive', f'if=none,file={image},format=raw,id=disk{index}',
                    '-device', f'virtio-blk-pci,drive=disk{index}']
    failures = 0
    try:
        run(*command, timeout=args.timeout)
    except (subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        print(f'FAIL: boot: {error}')
        failures += 1
    text = log.read_text(errors='replace')
    for line in text.splitlines():
        if any(word in line for word in ('FAIL:', 'ext4', 'ext:', 'PANIC')):
            print(line)
    if 'ext4 disk self test done:' not in text or ', 0 failed' not in text:
        print('FAIL: the selftest did not pass')
        failures += 1
    for image in images:
        result = subprocess.run(['e2fsck', '-fn', str(image)], check=False,
                                capture_output=True, text=True)
        print(f'{"ok" if not result.returncode else "FAIL"}: e2fsck {image.name}')
        if result.returncode:
            print(result.stdout + result.stderr)
            failures += 1
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
