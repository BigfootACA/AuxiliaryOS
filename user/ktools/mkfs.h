/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTOOLS_MKFS_H
#define KTOOLS_MKFS_H

#include"ktools.h"
#include"../libmkfs/internal.h"

typedef int(*mkfs_operation)(mkfs_disk*,uint64_t,uint64_t,uint64_t,char*,size_t);
extern int mkfs_parse_range(const char*text,uint64_t*start,uint64_t*size);
extern int mkfs_run(int argc,char**argv,mkfs_operation op,bool blocks);
#endif
