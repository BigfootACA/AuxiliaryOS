/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_DCACHE_H
#define KERNEL_FS_DCACHE_H
#include<kernel/fs/inode.h>

/* Namespace lock precedes driver locks; cache spinlocks never cover callbacks. */
extern int dcache_lookup(file*parent,file**out,const char*name,file_flag flags);
extern void dcache_invalidate(filesystem*sb);
extern size_t shrink_dcache_sb(filesystem*sb,size_t target);
extern size_t dcache_count(filesystem*sb);
extern void dcache_init(void);
extern int dcache_mutation_begin(filesystem*sb);
extern void dcache_mutation_end(filesystem*sb);
#endif
