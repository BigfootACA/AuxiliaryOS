#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Write kernel/fs/f2fs/utf8data.bin from the utf8data.c that Linux's
fs/unicode/mkutf8data.c generates; see kernel/fs/f2fs/utf8data.md.

  utils/utf8data-bin.py path/to/utf8data.c [--check]
"""
import argparse
import pathlib
import re
import sys

TOP = pathlib.Path(__file__).resolve().parent.parent
BINARY = TOP / 'kernel/fs/f2fs/utf8data.bin'


def trie(text):
    found = re.search(r'\butf8data\[(\d+)\] = \{(.*?)\};', text, re.S)
    if not found:
        sys.exit('no utf8data[] array')
    body = re.sub(r'/\*.*?\*/', '', found.group(2), flags=re.S)
    data = bytes(int(value, 16) for value in re.findall(r'0x([0-9a-fA-F]{2})', body))
    if len(data) != int(found.group(1)):
        sys.exit(f'utf8data[{found.group(1)}] lists {len(data)} bytes')
    return data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('source', type=pathlib.Path)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    data = trie(args.source.read_text())
    if args.check:
        same = data == BINARY.read_bytes()
        print(f"{BINARY.relative_to(TOP)}: {'same' if same else 'DIFFERS'}")
        return not same
    BINARY.write_bytes(data)
    print(f'{BINARY.relative_to(TOP)}: {len(data)} bytes')
    return 0


if __name__ == '__main__':
    sys.exit(main())
