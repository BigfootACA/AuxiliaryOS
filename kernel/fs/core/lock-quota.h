/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_FS_LOCK_QUOTA_H
#define _KERNEL_FS_LOCK_QUOTA_H

#include<stdbool.h>
#include<stdint.h>

#define LOCK_QUOTA_PER_USER 4096
#define LOCK_QUOTA_GLOBAL 32768

extern bool file_lock_quota_acquire(uint32_t uid,uint64_t limit);
extern void file_lock_quota_release(uint32_t uid);

#endif
