/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/kexec-linux.h>
#include<errno.h>

#if defined(__arm__)
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>

static intn_t sys_kexec_unsupported(uintn_t a0, uintn_t a1, uintn_t a2,
				    uintn_t a3, uintn_t a4, uintn_t a5)
{
	(void)a0;
	(void)a1;
	(void)a2;
	(void)a3;
	(void)a4;
	(void)a5;
	return -ENOSYS;
}

REGISTER_SYSCALL(
	kexec_load, SYS_kexec_load, "kexec_load", sys_kexec_unsupported
);
REGISTER_SYSCALL(
	kexec_file_load, SYS_kexec_file_load, "kexec_file_load",
	sys_kexec_unsupported
);
#endif

int kexec_linux_load(struct mm_struct*mm,uintn_t entry,size_t count,uintn_t segments,uintn_t flags){
	(void)mm;
	(void)entry;
	(void)count;
	(void)segments;
	(void)flags;
	return ENOSYS;
}

int kexec_linux_file_load(struct mm_struct*mm,int kernel_fd,int initrd_fd,size_t length,uintn_t commandline,uintn_t flags){
	(void)mm;
	(void)kernel_fd;
	(void)initrd_fd;
	(void)length;
	(void)commandline;
	(void)flags;
	return ENOSYS;
}

int kexec_linux_unload(void){
	return ENOSYS;
}

int kexec_linux_execute(void){
	return ENOSYS;
}

bool kexec_linux_loaded(void){
	return false;
}

bool kexec_linux_crash_loaded(void){
	return false;
}

void kexec_linux_status_get(kexec_linux_status*status){
	if(status)*status=(kexec_linux_status){0};
}

void kexec_linux_set_observer(kexec_linux_observer callback,void*context){
	(void)callback;
	(void)context;
}
