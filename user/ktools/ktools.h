/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_H
#define KTOOLS_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/stat.h>

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

typedef int(*ktool_fn)(int,char**);
typedef struct ktool_applet{
	const char*name;
	ktool_fn fn;
}ktool_applet;

extern const char*ktool_name;

const char*ktool_basename(const char*path);
void ktool_error(const char*fmt,...);
void ktool_perror(const char*path);
bool ktool_parse_u64(const char*value,uint64_t*out,int base);
int ktool_write_all(int fd,const void*buf,size_t len);

#endif
