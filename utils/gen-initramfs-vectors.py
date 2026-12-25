#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Write the initramfs codec test vectors: two newc archives, then each codec.

Needs the gzip, xz, lz4 and zstd tools; the build only reads the committed
files.  The compressed bytes depend on the tool versions: they match with
gzip 1.14, XZ Utils 5.8.2, lz4 1.10.0, zstd 1.5.7 and Python 3.14.
"""

import argparse
import bz2
import lzma
import pathlib
import subprocess


def entry(inode, name, data):
    fields = (inode, 0o100644, 0, 0, 1, 0, len(data), 0, 0, 0, 0,
              len(name) + 1, 0)
    header = b"070701" + b"".join(b"%08x" % field for field in fields)
    named = header + name + b"\0"
    named += bytes(-len(named) % 4)
    return named + data + bytes(-len(data) % 4)


def archive(files):
    image = b"".join(
        entry(inode, name, data)
        for inode, (name, data) in enumerate(files, 1)
    )
    return image + entry(len(files) + 1, b"TRAILER!!!", b"")


def tool(data, *command):
    return subprocess.run(command, input=data, capture_output=True, check=True).stdout


def vectors():
    one = archive([(b"a", b"first\n")])
    two = archive([(b"a", b"second\n"), (b"b", b"bee\n")])
    return {
        "one.cpio": one,
        "two.cpio": two,
        "two.cpio.gz": tool(two, "gzip", "-9", "-n", "-c"),
        "two.cpio.xz": tool(two, "xz", "-c", "-6"),
        "two.cpio.lzma": lzma.compress(two, format=lzma.FORMAT_ALONE),
        "one.cpio.bz2": bz2.compress(one, 9),
        "one.cpio.legacy.lz4": tool(one, "lz4", "-l", "-9", "-c"),
        "two.cpio.lz4": tool(two, "lz4", "-9", "-c"),
        "one.cpio.zst": tool(one, "zstd", "-19", "-c"),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default = pathlib.Path(__file__).parent.parent / "kernel/tests/fixtures/initramfs-vectors"
    parser.add_argument("output", type=pathlib.Path, nargs="?", default=default)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    for name, data in vectors().items():
        (args.output / name).write_bytes(data)


if __name__ == "__main__":
    main()
