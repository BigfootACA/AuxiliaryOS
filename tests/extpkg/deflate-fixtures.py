#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build matching ZIP entries with complete and truncated DEFLATE streams."""
import pathlib
import stat
import struct
import zlib


def archive(stream, payload):
    name = b"payload.txt"
    crc = zlib.crc32(payload)
    local = struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, 0, 8, 0, 0,
                        crc, len(stream), len(payload), len(name), 0)
    central = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, (3 << 8) | 20,
                          20, 0, 8, 0, 0, crc, len(stream), len(payload),
                          len(name), 0, 0, 0, 0, (stat.S_IFREG | 0o644) << 16, 0)
    end = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 1, 1,
                      len(central) + len(name), len(local) + len(name) + len(stream), 0)
    return local + name + stream + central + name + end


def main():
    payload = b"hello zip\n"
    # A non-final stored block followed by a final empty stored block.
    block = b"\x00" + struct.pack("<HH", len(payload), len(payload) ^ 0xFFFF) + payload
    complete = block + b"\x01\x00\x00\xff\xff"
    fixtures = pathlib.Path(__file__).parent / "fixtures"
    for name, stream, eof in (("complete-deflate.zip", complete, True),
                              ("truncated-deflate.zip", block, False)):
        decoder = zlib.decompressobj(-15)
        assert decoder.decompress(stream) == payload
        assert decoder.eof == eof
        (fixtures / name).write_bytes(archive(stream, payload))


if __name__ == "__main__":
    main()
