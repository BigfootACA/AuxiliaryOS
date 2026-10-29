#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a concatenated initrd from the initramfs codec test vectors."""

import pathlib
import re
import sys


def vectors(path):
    text = pathlib.Path(path).read_text()
    found = {}
    for match in re.finditer(
        r"static const uint8_t (\w+)\[\]=\{(.*?)\};", text, re.S
    ):
        found[match.group(1)] = bytes(
            int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]+)", match.group(2))
        )
    return found


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: build-concat-initramfs.py OUTPUT BASE VECTORS")
    output, base, header = sys.argv[1:]
    images = vectors(header)
    order = (
        "initramfs_one",
        "initramfs_gzip_two",
        "initramfs_lz4_legacy_one",
        "initramfs_zstd_one",
        "initramfs_xz_two",
        "initramfs_lzma_two",
        "initramfs_bzip2_one",
        "initramfs_lz4_frame_two",
    )
    image = bytearray()
    for name in order:
        image += images[name]
        image += bytes(4)
    image += bytes(16)
    image += pathlib.Path(base).read_bytes()
    pathlib.Path(output).write_bytes(image)


if __name__ == "__main__":
    main()
