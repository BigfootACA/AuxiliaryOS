/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef LOGCAT_H
#define LOGCAT_H
#include<aux-log.h>
extern int logcat_priority(char letter);
extern int logcat_format(const aux_log_record*r,const char*format,char*text,size_t size);
#endif
