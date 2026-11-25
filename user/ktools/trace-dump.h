/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTOOLS_TRACE_DUMP_H
#define KTOOLS_TRACE_DUMP_H
#include<ipcbus.h>

typedef int(*trace_read_fn)(int bus,int64_t capture,int64_t offset,ipcbus_result*out);
extern int trace_dump_file(int bus,const char*path,trace_read_fn read_page);
#endif
