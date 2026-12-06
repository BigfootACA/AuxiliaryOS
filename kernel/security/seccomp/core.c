/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<kernel/mm/vma.h>
#include<kernel/task/syscall.h>
#include<kernel/security/seccomp.h>
#include"seccomp-private.h"

struct seccomp_filter*seccomp_filter_get(struct seccomp_filter*filter){
	if(!filter)return NULL;
	uint32_t refs=__atomic_load_n(&filter->refs,__ATOMIC_RELAXED);
	do{
		if(refs==UINT32_MAX)return filter;
	}while(!__atomic_compare_exchange_n(&filter->refs,&refs,refs+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED));
	return filter;
}

void seccomp_filter_put(struct seccomp_filter*filter){
	while(filter){
		uint32_t refs=__atomic_load_n(&filter->refs,__ATOMIC_RELAXED);
		do{
			if(refs==UINT32_MAX)return;
		}while(!__atomic_compare_exchange_n(&filter->refs,&refs,refs-1,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED));
		if(refs!=1)return;
		struct seccomp_filter*prev=filter->prev;
		free(filter);
		filter=prev;
	}
}

unsigned seccomp_filter_count(const task*t){
	struct seccomp_filter*filter=__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE);
	return filter?filter->count:0;
}

int seccomp_install(task*t,uintn_t program){
	struct sock_fprog prog;
	struct seccomp_filter*filter,*prev;
	unsigned total;
	int r;
#if !defined(HAVE_cpu_context_aarch64)&&!defined(HAVE_cpu_context_arm)&&!defined(HAVE_cpu_context_x86_64)&&!defined(HAVE_cpu_context_riscv)
	return EINVAL;
#endif
	if(!t||!t->mm)return ESRCH;
	if(!t->no_new_privs)return EACCES;
	if(mm_copy_from_user(t->mm,&prog,program,sizeof(prog)))return EFAULT;
	if(!prog.len||prog.len>SECCOMP_MAX_INSNS)return EINVAL;
	prev=__atomic_load_n(&t->seccomp,__ATOMIC_ACQUIRE);
	total=prog.len+(prev?prev->path_insns+4:0);
	if(total>SECCOMP_MAX_PATH)return ENOMEM;
	filter=malloc(sizeof(*filter)+prog.len*sizeof(*filter->insns));
	if(!filter)return ENOMEM;
	if(mm_copy_from_user(t->mm,filter->insns,(uintn_t)prog.filter,prog.len*sizeof(*filter->insns)))r=EFAULT;
	else r=seccomp_filter_validate(filter->insns,prog.len);
	if(r){free(filter);return r;}
	filter->refs=1;
	filter->len=prog.len;
	filter->path_insns=total;
	filter->count=prev?prev->count+1:1;
	/* The task's old reference becomes the new filter's parent reference. */
	filter->prev=prev;
	__atomic_store_n(&t->seccomp,filter,__ATOMIC_RELEASE);
	return 0;
}

static intn_t sys_seccomp(uintn_t operation,uintn_t flags,uintn_t args,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	uint32_t action;
	(void)a3;(void)a4;(void)a5;
	if(!t||!t->mm)return -ESRCH;
	if(flags)return -EINVAL;
	switch(operation){
		case SECCOMP_SET_MODE_FILTER:return -seccomp_install(t,args);
		case SECCOMP_GET_ACTION_AVAIL:
			if(mm_copy_from_user(t->mm,&action,args,sizeof(action)))return -EFAULT;
			return action==SECCOMP_RET_ALLOW||action==SECCOMP_RET_ERRNO?0:-EOPNOTSUPP;
		default:return -EINVAL;
	}
}

REGISTER_SYSCALL(seccomp,SYS_seccomp,"seccomp",sys_seccomp);
