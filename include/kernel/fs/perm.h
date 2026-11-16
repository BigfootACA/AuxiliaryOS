/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_PERM_H
#define KERNEL_FS_PERM_H
#include<kernel/fs/filesystem.h>
typedef struct file_perm_change file_perm_change;
extern file_perm_change*file_perm_change_begin(file*fo);
extern void file_perm_change_end(file_perm_change*change);
/* The caller holds the object's permission change lock. */
extern int file_drop_privs_locked(file*fo);
extern int file_remove_caps_locked(file*fo);
#endif
