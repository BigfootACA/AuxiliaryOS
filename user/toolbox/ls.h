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
	LS_FORMAT_COMMAS,
	LS_FORMAT_LONG,
}ls_format;

typedef enum ls_sort{
	LS_SORT_NAME,
	LS_SORT_NONE,
	LS_SORT_SIZE,
	LS_SORT_TIME,
	LS_SORT_VERSION,
	LS_SORT_EXTENSION,
	LS_SORT_WIDTH,
}ls_sort;

typedef enum ls_time{
	LS_TIME_MODIFY,
	LS_TIME_ACCESS,
	LS_TIME_CHANGE,
}ls_time;

typedef enum ls_indicator{
	LS_INDICATOR_NONE,
	LS_INDICATOR_SLASH,
	LS_INDICATOR_FILE_TYPE,
	LS_INDICATOR_CLASSIFY,
}ls_indicator;

typedef enum ls_quote{
	LS_QUOTE_LITERAL,
	LS_QUOTE_ESCAPE,
	LS_QUOTE_QUESTION,
	LS_QUOTE_DOUBLE,
	LS_QUOTE_SHELL,
	LS_QUOTE_SHELL_ALWAYS,
	LS_QUOTE_SHELL_ESCAPE,
	LS_QUOTE_SHELL_ESCAPE_ALWAYS,
}ls_quote;

typedef struct ls_options{
	bool all,almost_all,directory,recursive,reverse,group_directories;
	bool inode,blocks,human,si,follow_all,follow_command_line;
	bool ignore_backups,zero,color,hyperlink,width_set,scale_sizes;
	bool show_owner,show_group,numeric_ids;
	ls_format format;
	ls_sort sort;
	ls_time time;
	ls_indicator indicator;
	ls_quote quote;
	size_t width;
	unsigned long long block_size;
	const char*block_suffix;
	const char*time_format;
	const char**ignore_patterns;
	size_t ignore_count;
	const char**hide_patterns;
	size_t hide_count;
}ls_options;

int ls_print_names(
	const char*directory,char**names,size_t count,const ls_options*options
);
int ls_entry_stat(
	const char*directory,const char*lookup,const ls_options*options,
	char path[2048],struct stat*st
);
void ls_format_size(
	unsigned long long value,const ls_options*options,char*out,size_t size
);
char*ls_quoted_name(const char*name,ls_quote quote);

#endif
