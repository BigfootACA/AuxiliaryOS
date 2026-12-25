/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _INITRAMFS_TEST_VECTORS_H
#define _INITRAMFS_TEST_VECTORS_H

#define INITRAMFS_ONE_SIZE 244
#define INITRAMFS_TWO_SIZE 360
#define INITRAMFS_GZIP_TWO_SIZE 95
#define INITRAMFS_XZ_TWO_SIZE 144
#define INITRAMFS_LZMA_TWO_SIZE 90
#define INITRAMFS_BZIP2_ONE_SIZE 105
#define INITRAMFS_LZ4_LEGACY_ONE_SIZE 85
#define INITRAMFS_LZ4_FRAME_TWO_SIZE 115
#define INITRAMFS_ZSTD_ONE_SIZE 79

#ifndef _ASM_FILE
#include<stdint.h>

/* Small newc archives and the same bytes after each initramfs codec. */
extern const uint8_t initramfs_one[INITRAMFS_ONE_SIZE];
extern const uint8_t initramfs_two[INITRAMFS_TWO_SIZE];
extern const uint8_t initramfs_gzip_two[INITRAMFS_GZIP_TWO_SIZE];
extern const uint8_t initramfs_xz_two[INITRAMFS_XZ_TWO_SIZE];
extern const uint8_t initramfs_lzma_two[INITRAMFS_LZMA_TWO_SIZE];
extern const uint8_t initramfs_bzip2_one[INITRAMFS_BZIP2_ONE_SIZE];
extern const uint8_t initramfs_lz4_legacy_one[INITRAMFS_LZ4_LEGACY_ONE_SIZE];
extern const uint8_t initramfs_lz4_frame_two[INITRAMFS_LZ4_FRAME_TWO_SIZE];
extern const uint8_t initramfs_zstd_one[INITRAMFS_ZSTD_ONE_SIZE];
#endif
#endif
