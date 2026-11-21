/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TASK_SYSCALL_FILE_PRIVATE_H
#define _KERNEL_TASK_SYSCALL_FILE_PRIVATE_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<fcntl.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<context.h>
#include"../task.h"
#include<kernel/core/iovec.h>
#include<kernel/task/fd.h>
#include<kernel/task/file-url.h>

extern mm_struct*syscall_file_mm(void);
extern bool syscall_file_user_range(mm_struct*mm,uintn_t start,size_t len);
extern bool syscall_file_user_write_range(mm_struct*mm,uintn_t start,size_t len);
extern int syscall_file_import_iov(
	mm_struct*mm,uintn_t vec,size_t count,
	kernel_iovec*stack,size_t stack_count,kernel_iovec**out,size_t*total
);
extern file_flag syscall_file_oflags_to_file(uintn_t flags);
extern uintn_t syscall_file_to_oflags(file_flag flags);
extern int syscall_file_dirfd_base(uintn_t dirfd,const char*path,file**out);
extern int syscall_file_open(file*parent,file**out,const char*path,file_flag flags);
extern int syscall_file_open_mode(
	file*parent,file**out,const char*path,file_flag flags,mode_t mode
);
extern int syscall_file_path_parent(
	uintn_t dirfd,char*path,file**parent,char**leaf
);
extern intn_t syscall_file_renameat(uintn_t olddir,uintn_t oldpath,uintn_t newdir,uintn_t newpath,uintn_t flags);
extern int syscall_file_path(
	uintn_t dirfd,uintn_t upath,uintn_t flags,file**out
);
extern int syscall_file_stat(file*fo,struct stat*status);
extern intn_t syscall_file_statfs_copy(file*fo,uintn_t user);
extern intn_t syscall_file_write(uintn_t fd,uintn_t buf,uintn_t len,uintn_t a3,uintn_t a4,uintn_t a5);

#endif
