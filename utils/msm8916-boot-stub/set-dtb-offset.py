#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Record the offset of the embedded device tree in the arm64 Image header."""

import struct
import subprocess
import sys

DTB_OFFSET_FIELD = 0x2C


def symbol_offset(elf, name):
    out = subprocess.run(['nm', elf], check=True, capture_output=True, text=True)
    for line in out.stdout.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] == name:
            return int(fields[0], 16)
    raise SystemExit('%s: no symbol %s' % (elf, name))


def main():
    elf, image, load_addr = sys.argv[1], sys.argv[2], int(sys.argv[3], 0)
    offset = symbol_offset(elf, 'stub_dtb_start') - load_addr
    with open(image, 'r+b') as f:
        f.seek(DTB_OFFSET_FIELD)
        f.write(struct.pack('<I', offset))
    print('  DTB     offset %#x' % offset)


main()
