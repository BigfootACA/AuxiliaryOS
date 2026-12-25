#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Write user/desktop-shell/icons/*.bin, the pixels the desktop shell embeds, from
the PNG of the same name. Needs Pillow.

  utils/desktop-shell-icons.py [--check]
"""
import argparse
import pathlib
import sys

from PIL import Image

TOP = pathlib.Path(__file__).resolve().parent.parent
ICONS = TOP / 'user/desktop-shell/icons'


def pixels(path):
    with Image.open(path) as image:
        if image.size != (24, 24) or image.mode != 'RGBA':
            sys.exit(f'{path.name}: {image.mode} {image.size}, not RGBA 24x24')
        # ARGB8888 as LVGL reads it on a little endian machine
        return image.tobytes('raw', 'BGRA')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    failed = 0
    for source in sorted(ICONS.glob('*.png')):
        binary = source.with_suffix('.bin')
        data = pixels(source)
        if args.check:
            same = binary.exists() and data == binary.read_bytes()
            failed |= not same
            result = 'same' if same else 'DIFFERS'
        else:
            binary.write_bytes(data)
            result = 'written'
        print(f'{binary.relative_to(TOP)}: {len(data)} bytes, {result}')
    return failed


if __name__ == '__main__':
    sys.exit(main())
