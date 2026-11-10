/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef KTOOLS_IPCBUS_COMMON_H
#define KTOOLS_IPCBUS_COMMON_H

#include"ktools.h"
#include<limits.h>
#include<ipcbus.h>

int ktool_ipcbus_open(void);
void ktool_ipcbus_close(int bus);
int ktool_ipcbus_read_int(int bus,const char*path,const char*name,int64_t*value);
char*ktool_ipcbus_read_string(int bus,const char*path,const char*name);
int ktool_ipcbus_write_int(int bus,const char*path,const char*name,int64_t value);
int ktool_ipcbus_write_string(int bus,const char*path,const char*name,const char*value);
int ktool_ipcbus_listing_paths(ipcbus_view listing,const char*prefix,char***paths,size_t*count);
int ktool_ipcbus_paths(int bus,const char*prefix,char***paths,size_t*count);
void ktool_ipcbus_free_paths(char**paths,size_t count);
bool ktool_ipcbus_path_index(const char*path,const char*prefix,unsigned*index);
char*ktool_ipcbus_hz(char*out,size_t size,int64_t hz);
bool ktool_ipcbus_parse_hz(const char*text,int64_t*out);

#endif
