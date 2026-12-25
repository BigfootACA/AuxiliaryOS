/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The files are written by utils/gen-initramfs-vectors.py. */
#include"initramfs-vectors.h"

/* The assembler holds each file to the size C is told. */
	.macro vector name, file, size
	.section .rodata.\name,"a",%progbits
	.balign 8
	.global \name
	.type \name,%object
\name:
	.incbin "kernel/tests/fixtures/initramfs-vectors/\file"
	.if . - \name - \size
	.error "\file: size differs from initramfs-vectors.h"
	.endif
	.size \name,. - \name
	.endm

	vector initramfs_one, one.cpio, INITRAMFS_ONE_SIZE
	vector initramfs_two, two.cpio, INITRAMFS_TWO_SIZE
	vector initramfs_gzip_two, two.cpio.gz, INITRAMFS_GZIP_TWO_SIZE
	vector initramfs_xz_two, two.cpio.xz, INITRAMFS_XZ_TWO_SIZE
	vector initramfs_lzma_two, two.cpio.lzma, INITRAMFS_LZMA_TWO_SIZE
	vector initramfs_bzip2_one, one.cpio.bz2, INITRAMFS_BZIP2_ONE_SIZE
	vector initramfs_lz4_legacy_one, one.cpio.legacy.lz4, INITRAMFS_LZ4_LEGACY_ONE_SIZE
	vector initramfs_lz4_frame_two, two.cpio.lz4, INITRAMFS_LZ4_FRAME_TWO_SIZE
	vector initramfs_zstd_one, one.cpio.zst, INITRAMFS_ZSTD_ONE_SIZE
	.section .note.GNU-stack,"",%progbits
