#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Rebuild user/gui/fonts/liberation_{sans,mono}_lat.ttf, the Latin faces embedded
in liblvgl and libgui, as subsets of Liberation 2.1.5. Each keeps the
characters the committed subset has. Needs fontTools.

  utils/liberation-font-subset.py /usr/share/fonts/liberation [--check]

With --check nothing is written: it fails unless the rebuilt bytes are the
committed ones.
"""
import argparse
import io
import pathlib
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

TOP = pathlib.Path(__file__).resolve().parent.parent
FONTS = {
    'LiberationSans-Regular.ttf': TOP / 'user/gui/fonts/liberation_sans_lat.ttf',
    'LiberationMono-Regular.ttf': TOP / 'user/gui/fonts/liberation_mono_lat.ttf',
}


def rebuild(upstream, path):
    current = TTFont(path)
    codes = sorted(current.getBestCmap())
    source = TTFont(upstream, recalcTimestamp=False)
    missing = set(codes) - set(source.getBestCmap())
    if missing:
        sys.exit(f'{upstream}: lacks {len(missing)} characters of {path.name}')
    options = subset.Options()
    options.name_IDs = ['*']
    options.layout_features = []
    options.notdef_outline = True
    options.recommended_glyphs = True
    options.drop_tables += ['GSUB', 'GPOS', 'GDEF', 'kern', 'FFTM', 'DSIG']
    subsetter = subset.Subsetter(options)
    subsetter.populate(unicodes=codes)
    subsetter.subset(source)
    # the only field that differs from one run to the next
    source['head'].modified = current['head'].modified
    data = io.BytesIO()
    subset.save_font(source, data, options)
    return len(codes), data.getvalue()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('upstream', type=pathlib.Path,
                        help='directory with the Liberation 2.1.5 TrueType files')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()

    failed = 0
    for name, path in FONTS.items():
        count, data = rebuild(args.upstream / name, path)
        if args.check:
            same = data == path.read_bytes()
            failed |= not same
            result = 'reproduced' if same else 'DIFFERS'
        else:
            path.write_bytes(data)
            result = 'written'
        print(f'{path.relative_to(TOP)}: {count} characters, {len(data)} bytes, {result}')
    return failed


if __name__ == '__main__':
    sys.exit(main())
