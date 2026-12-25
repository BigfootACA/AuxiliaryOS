#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a concatenated initrd from the initramfs codec test vectors."""

import pathlib
import sys


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: build-concat-initramfs.py OUTPUT BASE VECTORS")
    output, base, directory = sys.argv[1:]
    order = (
        "one.cpio",
        "two.cpio.gz",
        "one.cpio.legacy.lz4",
        "one.cpio.zst",
        "two.cpio.xz",
        "two.cpio.lzma",
        "one.cpio.bz2",
        "two.cpio.lz4",
    )
    image = bytearray()
    for name in order:
        image += (pathlib.Path(directory) / name).read_bytes()
        image += bytes(4)
    image += bytes(16)
    image += pathlib.Path(base).read_bytes()
    pathlib.Path(output).write_bytes(image)


if __name__ == "__main__":
    main()
