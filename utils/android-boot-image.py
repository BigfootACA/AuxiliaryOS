#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack an Android boot image (v0 header) from raw parts.

The header records the load addresses the Qualcomm bootloaders use for
MSM8916 by default, so the image can be inspected without guessing:

    kernel  0x80080000
    tags    0x81e00000
    ramdisk 0x82000000
"""

import argparse
import struct
import sys

HEADER_SIZE = 0x800
MAGIC = b'ANDROID!'


def pad(data, size):
    return data + b'\0' * (-len(data) % size)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--kernel', required=True)
    parser.add_argument('--ramdisk', required=True)
    parser.add_argument('--dt', help='QCDT dt.img (optional)')
    parser.add_argument('--cmdline', required=True)
    parser.add_argument('--output', required=True)
    parser.add_argument('--page-size', type=lambda v: int(v, 0), default=0x800)
    parser.add_argument('--kernel-addr', type=lambda v: int(v, 0), default=0x80080000)
    parser.add_argument('--ramdisk-addr', type=lambda v: int(v, 0), default=0x82000000)
    parser.add_argument('--tags-addr', type=lambda v: int(v, 0), default=0x81e00000)
    parser.add_argument('--name', default='')
    args = parser.parse_args()

    for text in (args.cmdline, args.name):
        limit = 512 if text is args.cmdline else 16
        if len(text.encode()) >= limit:
            raise SystemExit('%r does not fit the v0 header' % text)

    kernel = open(args.kernel, 'rb').read()
    ramdisk = open(args.ramdisk, 'rb').read()
    dt = open(args.dt, 'rb').read() if args.dt else b''

    header = struct.pack(
        '<8s10I16s512s32s1024s', MAGIC,
        len(kernel), args.kernel_addr,
        len(ramdisk), args.ramdisk_addr,
        0, 0,
        args.tags_addr,
        args.page_size,
        len(dt), 0,
        args.name.encode().ljust(16, b'\0'),
        args.cmdline.encode().ljust(512, b'\0'),
        b'\0' * 32, b'\0' * 1024)

    with open(args.output, 'wb') as out:
        out.write(pad(header, args.page_size))
        out.write(pad(kernel, args.page_size))
        out.write(pad(ramdisk, args.page_size))
        out.write(pad(dt, args.page_size))
    print('%s: kernel=%d ramdisk=%d dt=%d' %
          (args.output, len(kernel), len(ramdisk), len(dt)))


main()
