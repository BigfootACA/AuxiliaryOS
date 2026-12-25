/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<syscall.h>
#include<sys/kexec.h>

typedef enum kexec_syscall_number{
#if defined(__arm__)
	KEXEC_NR_LOAD=347,
	KEXEC_NR_FILE_LOAD=401,
#else
	KEXEC_NR_LOAD=104,
	KEXEC_NR_FILE_LOAD=294,
#endif
}kexec_syscall_number;

static int result(intn_t value){
	if(value<0){
		errno=(int)-value;
		return -1;
	}
	errno=0;
	return (int)value;
}

int kexec_load(unsigned long entry,unsigned long count,const struct kexec_segment*segments,unsigned long flags){
	return result(syscall(KEXEC_NR_LOAD,(uintn_t)entry,(uintn_t)count,(uintn_t)segments,(uintn_t)flags,0,0));
}

int kexec_file_load(int kernel_fd,int initrd_fd,unsigned long length,const char*commandline,unsigned long flags){
	return result(syscall(KEXEC_NR_FILE_LOAD,(uintn_t)kernel_fd,(uintn_t)initrd_fd,(uintn_t)length,(uintn_t)commandline,(uintn_t)flags,0));
}
