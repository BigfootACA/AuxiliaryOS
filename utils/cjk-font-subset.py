#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Rebuild user/gui/fonts/aux_cjk_ui.ttf, the CJK face the GUI falls back to,
as a subset of Noto Sans SC Regular (TrueType outlines, as FreeType here has
no CFF driver). It keeps every character the current subset has and adds
every non-ASCII character the user programs' sources and translations
(user/*/po/*.po) contain, so a new translation shows its text rather than
boxes. Needs fontTools.

  utils/cjk-font-subset.py [NotoSansSC-Regular.ttf] [--check]

With --check it only lists the characters the current subset lacks, and needs
no source font.
"""
import argparse
import pathlib
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

TOP = pathlib.Path(__file__).resolve().parent.parent
FONT = TOP / 'user/gui/fonts/aux_cjk_ui.ttf'
SUFFIXES = {'.c', '.h', '.po'}
# Third-party code ships its own messages; the GUI never shows them.
SKIP = {'upstream', 'iperf3'}


def source_characters():
    found = set()
    for path in (TOP / 'user').rglob('*'):
        if path.suffix not in SUFFIXES or SKIP & set(path.parts):
            continue
        try:
            text = path.read_text('utf-8')
        except (OSError, UnicodeDecodeError):
            continue
        found.update(ord(ch) for ch in text if ord(ch) >= 0x80)
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('source', nargs='?', help='NotoSansSC-Regular.ttf with glyf outlines')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    current = set(TTFont(FONT).getBestCmap())
    wanted = source_characters()
    missing = sorted(wanted - current)
    print('missing:', ''.join(map(chr, missing)) or 'none')
    if args.check:
        return 1 if missing else 0
    if not args.source:
        parser.error('a source font is required to rebuild the subset')
    source = TTFont(args.source)
    available = set(source.getBestCmap())
    if 'glyf' not in source:
        sys.exit(f'{args.source}: no TrueType outlines')
    keep = (current | wanted) & available
    options = subset.Options()
    options.name_IDs = []
    options.notdef_outline = True
    # The GUI renders unhinted (FT_LOAD_NO_HINTING).
    options.hinting = False
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=sorted(keep))
    subsetter.subset(source)
    source.save(FONT)
    print(f'{FONT.relative_to(TOP)}: {len(keep)} characters, {FONT.stat().st_size} bytes')
    unknown = wanted - available
    if unknown:
        print('not in the source font:', ''.join(map(chr, sorted(unknown))))
    return 0


if __name__ == '__main__':
    sys.exit(main())
