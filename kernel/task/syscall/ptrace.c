#include<errno.h>
#include"../task.h"
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/pid.h>

#define PTRACE_ATTACH 16
#define PTRACE_SEIZE 0x4206

static intn_t sys_ptrace(uintn_t request,uintn_t pid,uintn_t address,
	uintn_t data,uintn_t unused4,uintn_t unused5){
	task*target;
	bool allowed;
	(void)address;(void)data;(void)unused4;(void)unused5;
	if(request!=PTRACE_ATTACH&&request!=PTRACE_SEIZE)return -EOPNOTSUPP;
	if(!(target=task_find_vpid_get(pid)))return -ESRCH;
	allowed=task_ptrace_may_access(target,TASK_PTRACE_REALCREDS);
	task_put(target);
	return allowed?-EOPNOTSUPP:-EPERM;
}

REGISTER_SYSCALL(ptrace,SYS_ptrace,"ptrace",sys_ptrace);
