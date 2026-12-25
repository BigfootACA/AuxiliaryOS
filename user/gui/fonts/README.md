# Embedded Latin faces

`liberation_sans_lat.ttf` and `liberation_mono_lat.ttf` are 201-character
subsets of Liberation Sans and Liberation Mono Regular, release 2.1.5
(https://github.com/liberationfonts/liberation-fonts), under the SIL Open Font
License 1.1. `liberation_*_lat_ttf.S` include them in liblvgl and libgui.

To rebuild them from an installed Liberation 2.1.5:

    utils/liberation-font-subset.py /usr/share/fonts/liberation

The characters are those of the committed face. The committed modification time
is kept, so fontTools 4.61.1 reproduces the files byte for byte (`--check`).
Another fontTools release may order or encode tables differently: compare the
character set and glyphs then, not the bytes.
