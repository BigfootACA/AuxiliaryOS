/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_COMPARE_READER_H
#define TOOLBOX_COMPARE_READER_H

#include"toolbox.h"

typedef struct input_reader{
	int fd;
	const char*name;
	unsigned char buf[1024];
	size_t at,len;
	char*previous;
	size_t previous_len;
	bool have_previous,unordered;
}input_reader;

typedef struct text_line{
	char*data;
	size_t len;
}text_line;

int input_reader_byte(input_reader*reader,unsigned char*out);
int input_reader_open(input_reader*reader,const char*path);
void input_reader_close(input_reader*reader);

#endif
