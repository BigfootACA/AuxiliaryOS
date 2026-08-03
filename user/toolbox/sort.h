/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_SORT_H
#define TOOLBOX_SORT_H

#include"toolbox.h"

#define SORT_KEY_MAX 8

enum sort_flags{
	SORT_BLANKS     = 1U<<0,
	SORT_DICTIONARY = 1U<<1,
	SORT_FOLD       = 1U<<2,
	SORT_PRINTABLE  = 1U<<3,
	SORT_NUMERIC    = 1U<<4,
	SORT_GENERAL    = 1U<<5,
	SORT_HUMAN      = 1U<<6,
	SORT_MONTH      = 1U<<7,
	SORT_VERSION    = 1U<<8,
	SORT_REVERSE    = 1U<<9,
};

#define SORT_MODE_MASK \
	(SORT_NUMERIC|SORT_GENERAL|SORT_HUMAN|SORT_MONTH|SORT_VERSION)

typedef struct sort_record{
	char*data;
	size_t len;
}sort_record;

typedef struct sort_key{
	unsigned start_field;
	unsigned end_field;
	unsigned start_char;
	unsigned end_char;
	unsigned flags;
}sort_key;

typedef struct sort_options{
	unsigned flags;
	sort_key keys[SORT_KEY_MAX];
	unsigned key_count;
	unsigned char separator;
	bool has_separator;
	bool stable;
	bool unique;
	unsigned check;
	bool zero;
	const char*output;
}sort_options;

enum sort_check_mode{
	SORT_CHECK_NONE,
	SORT_CHECK_DIAGNOSE,
	SORT_CHECK_QUIET,
};

int sort_record_compare(
	const sort_options*options,const sort_record*left,
	const sort_record*right,bool tie_break
);

#endif
