#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the AXRM table against a same-boot FDT and pre-add Windows RAM."""
import argparse
import struct
import zlib
from pathlib import Path


def check(ok, message):
    if not ok:
        raise ValueError(message)


def handover(fdt):
    start = fdt.index(b"AXUM")
    data = fdt[start:]
    _, version, granule, count, expected, zero = struct.unpack_from(">6I", data)
    check(version == 2 and granule == 4096 and 0 < count <= 64 and not zero, "AXUM header")
    end = 24 + count * 16
    blocks = list(struct.iter_unpack(">QQ", data[24:end]))
    total = sum(n for _, n in blocks)
    size = (total + 7) // 8
    bitmap = data[end:end+size]
    check(len(bitmap) == size, "short bitmap")
    check(zlib.crc32(data[:16] + bytes(4) + data[20:end] + bitmap) == expected, "AXUM CRC")
    ranges = []
    bit = limit = 0
    for address, pages in blocks:
        check(address >= limit and address % granule == 0 and pages, "AXUM range")
        limit = address + pages * granule
        ranges.append((address, limit, bit))
        bit += pages
    return ranges, bitmap


def windows(raw):
    check(len(raw) >= 20, "short resource list")
    top, _, _, _, count = struct.unpack_from("<5I", raw)
    check(top == 1 and len(raw) == 20 + 20 * count, "expected ARM64 CM_RESOURCE_LIST")
    for offset in range(20, len(raw), 20):
        kind, _, flags, base, size = struct.unpack_from("<BBHQI", raw, offset)
        check(kind in (3, 7) and size, "physical resource type")
        if kind == 7:
            size <<= {512: 8, 1024: 16, 2048: 32}[flags & 0xe00]
        yield base, base + size


def verify(axrm, fdt, raw, target_kib=None):
    check(len(axrm) == 40 + 16 * 8192 and sum(axrm) % 256 == 0, "AXRM size or checksum")
    check(struct.unpack_from("<4sIB", axrm) == (b"AXRM", len(axrm), 1), "AXRM header")
    check(axrm[10:24] == b"CLSFUNAUXOSRAM", "AXRM producer")
    count, = struct.unpack_from("<I", axrm, 36)
    check(count <= 8192, "AXRM count")
    ranges, bits = handover(fdt)
    online = list(windows(raw))
    previous = total = 0
    for base, pages in sorted(struct.iter_unpack("<QQ", axrm[40:40+count*16])):
        end = base + pages * 4096
        check(base and base % 4096 == 0 and pages and base >= previous and end < 2**63,
              f"invalid AXRM range at {base:#x}")
        previous = end
        check(not any(base < hi and lo < end for lo, hi in online), f"online RAM at {base:#x}")
        for lo, hi, first in ranges:
            if lo <= base and end <= hi:
                pos = first + (base - lo) // 4096
                for bit in range(pos, pos + pages):
                    check(not bits[bit // 8] & (1 << (bit % 8)),
                          f"unavailable page at {base + (bit-pos)*4096:#x}")
                break
        else:
            raise ValueError(f"address outside handover RAM at {base:#x}")
        total += pages
    initial = sum(hi-lo for lo, hi in online) // 1024
    wanted = total
    if target_kib is not None:
        check(target_kib > 0 and target_kib % 4 == 0 and
              initial <= target_kib <= initial + total * 4, "unreachable target")
        wanted = (target_kib - initial) // 4
    remaining = wanted
    accepted = 0
    for _, pages in sorted(struct.iter_unpack("<QQ", axrm[40:40+count*16])):
        if not remaining:
            break
        remaining -= min(remaining, pages)
        accepted += 1
    print(f"{count} runs, {total*4} KiB deferred, {initial} KiB online, "
          f"{accepted} runs to add, {wanted*4} KiB to add, {initial+wanted*4} KiB expected")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ("axrm", "fdt", "resource_hex"):
        cli.add_argument(name, type=Path)
    cli.add_argument("--target-kib", type=int, help="same-build cold boot visible KiB")
    args = cli.parse_args()
    verify(args.axrm.read_bytes(), args.fdt.read_bytes(), bytes.fromhex(args.resource_hex.read_text()),
           args.target_kib)
