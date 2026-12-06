/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE
#include<errno.h>
#include<stddef.h>
#include<stdio.h>
#include<linux/audit.h>
#include<linux/filter.h>
#include<linux/seccomp.h>
#include<sys/prctl.h>
#include<sys/syscall.h>
#include<unistd.h>

#if defined(__aarch64__)
#define NATIVE_ARCH AUDIT_ARCH_AARCH64
#elif defined(__x86_64__)
#define NATIVE_ARCH AUDIT_ARCH_X86_64
#elif defined(__arm__)
#define NATIVE_ARCH AUDIT_ARCH_ARM
#elif __riscv_xlen==64
#define NATIVE_ARCH AUDIT_ARCH_RISCV64
#else
#define NATIVE_ARCH AUDIT_ARCH_RISCV32
#endif

int main(void){
	struct sock_filter filter[]={
		BPF_STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,arch)),
		BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K,NATIVE_ARCH,1,0),
		BPF_STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EPERM),
		BPF_STMT(BPF_LD|BPF_W|BPF_ABS,offsetof(struct seccomp_data,nr)),
		BPF_JUMP(BPF_JMP|BPF_JEQ|BPF_K,SYS_getpid,0,1),
		BPF_STMT(BPF_RET|BPF_K,SECCOMP_RET_ERRNO|EACCES),
		BPF_STMT(BPF_RET|BPF_K,SECCOMP_RET_ALLOW),
	};
	struct sock_fprog prog={sizeof(filter)/sizeof(*filter),filter};
	if(prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)||syscall(SYS_seccomp,SECCOMP_SET_MODE_FILTER,0,&prog))return 1;
	errno=0;
	if(syscall(SYS_getpid)!=-1||errno!=EACCES)return 2;
	if(prctl(PR_GET_SECCOMP,0,0,0,0)!=SECCOMP_MODE_FILTER)return 3;
	puts("LINUX_STATIC_SECCOMP_PASS: native arch/nr and ERRNO verified");
	return 0;
}
