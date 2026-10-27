/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_SYSFS_COMMON_H
#define KTOOLS_SYSFS_COMMON_H

#include"ktools.h"

extern const char*ktool_sysroot;

void ktool_set_sysroot(const char*root);
int ktool_sysfs_path(char*out,size_t size,const char*path);
char*ktool_sysfs_read(const char*path,size_t*length);
int ktool_sysfs_read_ll(const char*path,long long*value);
int ktool_sysfs_write(const char*path,const char*text);
char**ktool_sysfs_list(const char*path,const char*prefix,size_t*count);
void ktool_sysfs_free_list(char**list,size_t count);
bool ktool_sysfs_name_is(const char*name,const char*prefix,const char*const*suffix);
int ktool_print_text(FILE*stream,const char*text);

#endif
