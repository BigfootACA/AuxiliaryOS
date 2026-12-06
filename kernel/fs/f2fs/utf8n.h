/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef F2FS_UTF8N_H
#define F2FS_UTF8N_H

#include <kernel/fs/unicode.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#define UTF8HANGULLEAF 12

struct utf8cursor{
	const struct unicode_map*um;
	enum utf8_normalization n;
	const char*s,*p,*ss,*sp;
	unsigned int len,slen;
	short int ccc,nccc;
	unsigned char hangul[UTF8HANGULLEAF];
};

struct utf8data{
	unsigned int maxage;
	unsigned int offset;
};

struct utf8data_table{
	const unsigned int*utf8agetab;
	int utf8agetab_size;
	const struct utf8data*utf8nfdicfdata;
	int utf8nfdicfdata_size;
	const struct utf8data*utf8nfdidata;
	int utf8nfdidata_size;
	const unsigned char*utf8data;
};

extern const struct utf8data_table utf8_data_table;
extern int utf8version_is_supported(const struct unicode_map*map,
	unsigned int version);
extern ssize_t utf8nlen(const struct unicode_map*map,
	enum utf8_normalization normalization,const char*name,size_t length);
extern int utf8ncursor(struct utf8cursor*cursor,const struct unicode_map*map,
	enum utf8_normalization normalization,const char*name,size_t length);
extern int utf8byte(struct utf8cursor*cursor);

#endif
