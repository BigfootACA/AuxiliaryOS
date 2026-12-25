/* SPDX-License-Identifier: GPL-2.0-only */
/* The normalization trie of utf8data.c, see utf8data.md. */

	.section .rodata.f2fs_utf8data,"a",%progbits

	.balign 8
	.global f2fs_utf8data
	.hidden f2fs_utf8data
	.type f2fs_utf8data, %object
f2fs_utf8data:
	.incbin "kernel/fs/f2fs/utf8data.bin"
	/* the offsets in utf8data.c's tables point into this many bytes */
	.if (. - f2fs_utf8data) != 64256
	.error "utf8data.bin does not match utf8data.c"
	.endif
	.size f2fs_utf8data, .-f2fs_utf8data

	.section .note.GNU-stack,"",%progbits
