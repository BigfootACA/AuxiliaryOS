/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_FS_UNICODE_H
#define KERNEL_FS_UNICODE_H

#include <stddef.h>
#include <stdint.h>

#define FS_UNICODE_VERSION_12_1 0x000c0100U

struct utf8data;
struct utf8data_table;

enum utf8_normalization{
	UTF8_NFDI,
	UTF8_NFDICF,
	UTF8_NMAX,
};

typedef struct unicode_map{
	unsigned int version;
	const struct utf8data*ntab[UTF8_NMAX];
	const struct utf8data_table*tables;
}fs_unicode_map;

extern int fs_unicode_map_init(fs_unicode_map*map,unsigned int version);
extern int fs_unicode_validate(const fs_unicode_map*map,const char*name,
	size_t length);
extern int fs_unicode_casefold(const fs_unicode_map*map,const char*name,
	size_t length,uint8_t*output,size_t capacity,size_t*used);

#endif
