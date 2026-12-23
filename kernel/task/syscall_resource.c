/* Process priority and resource accounting system calls. */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<context.h>
#include"task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/pid.h>
#include<sys/resource.h>

static task*priority_target(uintn_t who,bool*held){
	task*current=task_current();
	*held=false;
	if(!current)return NULL;
	if(!who)return current;
	*held=true;
	return task_find_vpid_get(who);
}

static intn_t sys_getpriority(
	uintn_t which,uintn_t who,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	bool held;
	int nice_value,r;
	task*t;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(which!=PRIO_PROCESS)return -EINVAL;
	if(unlikely(!(t=priority_target(who,&held))))return -ESRCH;
	r=task_get_nice(t,&nice_value);
	if(held)task_put(t);
	if(r!=0)return -r;
	/* Linux returns 20-nice internally so every successful value is positive. */
	return 20-nice_value;
}

static intn_t sys_setpriority(
	uintn_t which,uintn_t who,uintn_t value,uintn_t a3,uintn_t a4,uintn_t a5
){
	bool held;
	int r,nice_value=(int)(intn_t)value;
	task*t;
	(void)a3;(void)a4;(void)a5;
	if(which!=PRIO_PROCESS)return -EINVAL;
	if(nice_value<-20||nice_value>19)return -EINVAL;
	if(unlikely(!(t=priority_target(who,&held))))return -ESRCH;
	if(t!=task_current()&&(!task_app_reaches_current(t)||
		(t->uid!=task_current()->euid&&t->euid!=task_current()->euid))&&
		/* usersns: global; resource priority is host-wide. */
		!task_capable(task_current(),NS_CAP_SYS_NICE))
		r=EPERM;
	else{
		int old_nice;
		r=task_get_nice(t,&old_nice);
		/* usersns: global; resource priority is host-wide. */
		if(!r&&nice_value<old_nice&&!task_capable(task_current(),NS_CAP_SYS_NICE))
			r=EACCES;
		if (!r && (t->cap_permitted & ~task_current()->cap_permitted) &&
		    !task_capable(task_current(), NS_CAP_SYS_NICE))
			r = EPERM;
		if(!r)r=task_set_nice(t,nice_value);
	}
	if(held)task_put(t);
	return r==0?0:-r;
}

static intn_t sys_getrusage(
	uintn_t who,uintn_t usage,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct rusage result;
	uint64_t runtime;
	mm_struct*mm;
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(unlikely(!t||!(mm=t->mm)||!usage))return -EFAULT;
	if((intn_t)who==RUSAGE_CHILDREN)runtime=0;
	else if((intn_t)who==RUSAGE_SELF)
		runtime=task_group_runtime_milliseconds(t->tgid);
	else if((intn_t)who==RUSAGE_THREAD)runtime=task_runtime_milliseconds(t);
	else return -EINVAL;
	memzero(&result,sizeof(result));
	result.ru_utime.tv_sec=(time_t)(runtime/1000);
	result.ru_utime.tv_usec=(suseconds_t)((runtime%1000)*1000);
	result.ru_nvcsw=(long)t->switches;
	if(mm_copy_to_user(mm,usage,&result,sizeof(result))!=0)return -EFAULT;
	return 0;
}

REGISTER_SYSCALL(getpriority,SYS_getpriority,"getpriority",sys_getpriority);
REGISTER_SYSCALL(setpriority,SYS_setpriority,"setpriority",sys_setpriority);
REGISTER_SYSCALL(getrusage,SYS_getrusage,"getrusage",sys_getrusage);
