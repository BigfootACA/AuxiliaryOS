# Built-in application icons

Each `*.png` (24x24 RGBA) is the editable source of the `*.bin` beside it: the
same pixels as ARGB8888 in LVGL's byte order (B, G, R, A), which `../icons.S`
includes.

The PNGs were derived from the arrays `icons.c` had since 7e78c5c608; the
original artwork is not in the repository. `data/icons/*.svg` is a different
set.

After editing a PNG, with Pillow installed:

    utils/desktop-shell-icons.py

`--check` fails when a `.bin` does not match its PNG.
