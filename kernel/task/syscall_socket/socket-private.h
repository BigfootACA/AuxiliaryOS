/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SYSCALL_SOCKET_SOCKET_PRIVATE_H
#define KERNEL_TASK_SYSCALL_SOCKET_SOCKET_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<sys/socket.h>
#include"../task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/mm/vma.h>
#include<kernel/net/socket.h>

typedef struct imported_message{
	struct msghdr user;
	socket_message message;
	socket_iovec*iov;
	size_t name_capacity;
	size_t control_capacity;
}imported_message;

typedef struct user_address_output{
	uintn_t address;
	uintn_t length;
	socklen_t capacity;
	bool enabled;
}user_address_output;

extern mm_struct*socket_syscall_mm(void);
extern int socket_fd_get(uintn_t fd,file**file_out,socket**socket_out);
extern int socket_call_flags(file*fo,uintn_t flags);
extern int address_from_user(mm_struct*mm,uintn_t user,uintn_t length,socket_address*address);
extern int address_output_prepare(mm_struct*mm,uintn_t address,uintn_t length,user_address_output*out);
extern int address_output_commit(mm_struct*mm,const user_address_output*out,const socket_address*address);
extern int message_import(mm_struct*mm,uintn_t user,int flags,bool receive,imported_message*imported);
extern void message_release(imported_message*imported);
extern int message_receive_commit(mm_struct*mm,uintn_t user,imported_message*imported);
extern intn_t sys_sendto(uintn_t fd,uintn_t buffer,uintn_t length,uintn_t flags,uintn_t user_address,uintn_t address_length);

#endif
