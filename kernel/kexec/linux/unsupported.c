/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/kexec-linux.h>
#include<errno.h>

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
