/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_FS_FILE_LOCK_H
#define _KERNEL_FS_FILE_LOCK_H

struct file;

#define FILE_LOCK_SH 1U
#define FILE_LOCK_EX 2U
#define FILE_LOCK_NB 4U
#define FILE_LOCK_UN 8U
#define FILE_LOCK_MAND 32U

extern int file_flock(struct file *file, unsigned int operation);
extern void file_flock_release(struct file *file);

#endif
