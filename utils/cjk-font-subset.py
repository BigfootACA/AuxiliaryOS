#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Rebuild user/gui/fonts/aux_cjk_ui.ttf, the CJK face the GUI falls back to,
as a subset of Noto Sans SC Regular (TrueType outlines, as FreeType here has
no CFF driver). It keeps every character the current subset has and adds
every non-ASCII character the user programs' sources, translations
(*/*/po/*.po), desktop entries and the packages under apps/ contain, so a new
translation or application name shows its text rather than boxes. Needs
fontTools.

With --gb2312 it writes user/gui/fonts/aux_cjk_gb2312.ttf instead: all of
GB2312 and a few UI symbols, for text that comes from outside such as Wi-Fi
SSIDs. That face is not embedded; an image installs it as
/usr/share/fonts/auxiliaryos/cjk-gb2312.ttf.

  utils/cjk-font-subset.py [NotoSansSC-Regular.ttf] [--check] [--gb2312]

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
GB2312_FONT = TOP / 'user/gui/fonts/aux_cjk_gb2312.ttf'
SOURCES = ('user', 'apps')
SUFFIXES = {'.c', '.h', '.po', '.desktop', '.xml', '.js', '.lua', '.css', '.json'}
# Third-party code ships its own messages; the GUI never shows them.
SKIP = {'upstream', 'iperf3'}


def source_characters():
    found = set()
    for path in (path for top in SOURCES for path in (TOP / top).rglob('*')):
        if path.suffix not in SUFFIXES or SKIP & set(path.parts):
            continue
        try:
            text = path.read_text('utf-8')
        except (OSError, UnicodeDecodeError):
            continue
        found.update(ord(ch) for ch in text if ord(ch) >= 0x80)
    return found


# Box drawing, arrows and blocks a UI may show beside GB2312 text; Noto Sans
# SC has no ► or ◄, so they are left out.
UI_SYMBOLS = '←↑→↓─│┌┐└┘├┤┬┴┼═║╒╓╔╕╖╗╘╙╚╛╜╝╞╟╠╡╢╣╤╥╦╧╨╩╪╫╬█░▲▼'


def charset_characters():
    """Text from outside the sources, such as Wi-Fi SSIDs: all of GB2312."""
    found = {ord(ch) for ch in UI_SYMBOLS}
    for lead in range(0xa1, 0xf8):
        for trail in range(0xa1, 0xff):
            try:
                found.add(ord(bytes((lead, trail)).decode('gb2312')))
            except UnicodeDecodeError:
                continue
    return found


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('source', nargs='?', help='NotoSansSC-Regular.ttf with glyf outlines')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--gb2312', action='store_true',
                        help='write the separate GB2312 face instead of the embedded subset')
    args = parser.parse_args()

    font = GB2312_FONT if args.gb2312 else FONT
    current = set(TTFont(font).getBestCmap()) if font.exists() else set()
    wanted = charset_characters() if args.gb2312 else source_characters()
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
    source.save(font)
    print(f"{font.relative_to(TOP)}: {len(keep)} characters, {font.stat().st_size} bytes")
    unknown = wanted - available
    if unknown:
        print('not in the source font:', ''.join(map(chr, sorted(unknown))))
    return 0


if __name__ == '__main__':
    sys.exit(main())
