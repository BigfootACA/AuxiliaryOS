/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTOOLS_MKFS_H
#define KTOOLS_MKFS_H

#include"ktools.h"
#include"../libmkfs/internal.h"

typedef int(*mkfs_operation)(mkfs_disk*,uint64_t,uint64_t,uint64_t);
int mkfs_parse_range(const char*text,uint64_t*start,uint64_t*size);
int mkfs_run(int argc,char**argv,mkfs_operation op,bool blocks);
extern int mkfs_ext4_main(int argc,char**argv);
extern int mkfs_exfat_main(int argc,char**argv);
extern int mkfs_f2fs_main(int argc,char**argv);
extern int resize_ext4_main(int argc,char**argv);
#endif
