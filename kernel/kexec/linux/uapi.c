/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/core/kexec-linux.h>
#include<kernel/ns/capable.h>

static struct mm_struct*caller_mm(void){
	task*caller=task_current();
	return caller?caller->mm:NULL;
}

static intn_t sys_kexec_load(uintn_t entry,uintn_t count,uintn_t segments,uintn_t flags,uintn_t unused4,uintn_t unused5){
	(void)unused4;
	(void)unused5;
	/* usersns: global; kexec changes the host boot image. */
	if(!task_capable(task_current(),NS_CAP_SYS_BOOT))return -EPERM;
	int error=kexec_linux_load(caller_mm(),entry,count,segments,flags);
	return error?-error:0;
}

static intn_t sys_kexec_file_load(uintn_t kernel_fd,uintn_t initrd_fd,uintn_t length,uintn_t commandline,uintn_t flags,uintn_t unused){
	(void)unused;
	/* usersns: global; kexec changes the host boot image. */
	if(!task_capable(task_current(),NS_CAP_SYS_BOOT))return -EPERM;
	int error=kexec_linux_file_load(caller_mm(),(int)kernel_fd,(int)initrd_fd,length,commandline,flags);
	return error?-error:0;
}

REGISTER_SYSCALL(kexec_load,SYS_kexec_load,"kexec_load",sys_kexec_load);
REGISTER_SYSCALL(kexec_file_load,SYS_kexec_file_load,"kexec_file_load",sys_kexec_file_load);
