#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Write user/libmkfs/exfat-upcase.bin, the up-case table mkfs stores on an exFAT
volume, from exfat-upcase.txt beside it.

  utils/exfat-upcase.py [--check]
"""
import argparse
import pathlib
import struct
import sys

TOP = pathlib.Path(__file__).resolve().parent.parent
TABLE = TOP / 'user/libmkfs/exfat-upcase.txt'
BINARY = TOP / 'user/libmkfs/exfat-upcase.bin'


def span(text):
    text, _, step = text.partition('/')
    first, _, last = text.partition('-')
    return range(int(first, 16), int(last or first, 16) + 1, int(step or 1))


def build(text):
    mapped, runs = {}, {}
    end = 0
    for number, line in enumerate(text.splitlines(), 1):
        fields = line.split('#')[0].split()
        if not fields:
            continue
        identity = fields[0] == 'identity'
        units = span(fields[1] if identity else fields[0])
        if len(fields) != 2 or not units or units[0] < end or units[-1] > 0xffff:
            sys.exit(f'{TABLE.name}:{number}: bad or out of order line')
        end = units[-1] + 1
        if identity:
            runs[units[0]] = len(units)
        else:
            target = int(fields[1], 16)
            mapped.update((unit, target + unit - units[0]) for unit in units)
    stored = []
    unit = 0
    while unit <= 0xffff:
        if unit in runs:
            stored += (0xffff, runs[unit])
            unit += runs[unit]
        else:
            stored.append(mapped.get(unit, unit))
            unit += 1
    return struct.pack(f'<{len(stored)}H', *stored)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    data = build(TABLE.read_text())
    if args.check:
        same = data == BINARY.read_bytes()
        print(f"{BINARY.relative_to(TOP)}: {len(data)} bytes, {'same' if same else 'DIFFERS'}")
        return not same
    BINARY.write_bytes(data)
    print(f'{BINARY.relative_to(TOP)}: {len(data)} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
