/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTEST_ACCESS_CLONE_H
#define KTEST_ACCESS_CLONE_H
#include<stdint.h>
#include<signal.h>
#include<syscall.h>
#include<sys/syscall.h>

typedef struct access_clone_args{
	uint64_t flags,pidfd,child_tid,parent_tid,exit_signal;
	uint64_t stack,stack_size,tls,set_tid,set_tid_size,cgroup;
}access_clone_args;

static inline intn_t access_clone3(uint64_t flags,int*pidfd){
	access_clone_args args={.flags=flags,.pidfd=(uintptr_t)pidfd,
		.exit_signal=SIGCHLD};
	return syscall(SYS_clone3,(uintn_t)&args,sizeof(args),0,0,0,0);
}
#endif
