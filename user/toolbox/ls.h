/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_LS_H
#define TOOLBOX_LS_H

#include"toolbox.h"

typedef enum ls_format{
	LS_FORMAT_SINGLE,
	LS_FORMAT_VERTICAL,
	LS_FORMAT_HORIZONTAL,
	LS_FORMAT_LONG,
}ls_format;

typedef struct ls_options{
	bool all;
	bool almost_all;
	bool directory;
	bool classify;
	bool width_set;
	ls_format format;
	size_t width;
}ls_options;

int ls_print_names(
	const char*directory,char**names,size_t count,const ls_options*options
);

#endif
