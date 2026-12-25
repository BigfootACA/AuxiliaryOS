# utf8data

`utf8data.bin` is the 64256-byte `utf8data[]` trie that F2FS case folding
reads. It and the integer tables kept in `utf8data.c` (GPL-2.0-only) are what
Linux `fs/unicode/mkutf8data.c` generates from the Unicode 12.1.0 Character
Database.

Where the committed bytes come from: they were moved out of `utf8data.c`
unchanged and compared equal to the array in Linux's
`fs/unicode/utf8data.c_shipped`. They have not been regenerated from the
Unicode files here.

To regenerate, put the Unicode files listed in Linux's
`fs/unicode/README.utf8data` in `fs/unicode/` of a Linux tree and run

    make REGENERATE_UTF8DATA=1 fs/unicode/

then, in this tree,

    utils/utf8data-bin.py path/to/linux/fs/unicode/utf8data.c

The script writes only the trie (`--check` only compares). Carry any change of
the integer tables into `utf8data.c` by hand.
