/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<config.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>

typedef struct user_utsname{
	char sysname[65];
	char nodename[65];
	char release[65];
	char version[65];
	char machine[65];
	char domainname[65];
}user_utsname;

typedef struct user_task_info{
	int64_t pid;
	int64_t ppid;
	int64_t pgid;
	int64_t sid;
	int32_t state;
	int32_t reserved;
	char name[32];
}user_task_info;

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static intn_t sys_kernel_ident(uintn_t buf,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	static const char ident[]="kernel "CONFIG_VERSION;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(buf&&len>0){
		if(!(mm=current_mm()))return -EFAULT;
		if(len>sizeof(ident))len=sizeof(ident);
		if(mm_copy_to_user(mm,buf,ident,len)!=0)return -EFAULT;
	}
	return (intn_t)sizeof(ident);
}

static intn_t sys_uname(uintn_t name,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	user_utsname info;
	mm_struct*mm=current_mm();
#if defined(HAVE_cpu_context_aarch64)
	static const char machine[]="aarch64";
#elif defined(HAVE_cpu_context_arm)
	static const char machine[]="armv7l";
#else
	static const char machine[]="unknown";
#endif
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!name)return -EFAULT;
	memzero(&info,sizeof(info));
	strlcpy(info.sysname,"AuxiliaryOS",sizeof(info.sysname));
	strlcpy(info.nodename,"kernel",sizeof(info.nodename));
	strlcpy(info.release,CONFIG_VERSION,sizeof(info.release));
	strlcpy(info.version,CONFIG_BUILD_DATE,sizeof(info.version));
	strlcpy(info.machine,machine,sizeof(info.machine));
	strlcpy(info.domainname,"localdomain",sizeof(info.domainname));
	return mm_copy_to_user(mm,name,&info,sizeof(info))==0?0:-EFAULT;
}

static intn_t sys_kernel_tasks(uintn_t buf,uintn_t count,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	list*item;
	size_t used=0,capacity=MIN((size_t)count,(size_t)128);
	user_task_info*info;
	mm_struct*mm=current_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!buf||capacity==0)return 0;
	if(unlikely(!(info=zalloc(capacity*sizeof(*info)))))return -ENOMEM;
	sched_lock_acquire();
	if((item=list_first(sched_tasks)))do{
		container_val(current,item,task,all);
		if(current->is_idle)continue;
		info[used].pid=current->pid;
		info[used].ppid=current->ppid;
		info[used].pgid=current->pgid;
		info[used].sid=current->sid;
		info[used].state=current->state;
		strlcpy(info[used].name,current->name?:"?",sizeof(info[used].name));
		used++;
		if(used>=capacity)break;
	}while((item=list_next(item)));
	sched_lock_release();
	if(mm_copy_to_user(mm,buf,info,used*sizeof(*info))!=0){
		free(info);
		return -EFAULT;
	}
	free(info);
	return (intn_t)used;
}

REGISTER_SYSCALL(kernel_ident,SYS_kernel_ident,"kernel_ident",sys_kernel_ident);
REGISTER_SYSCALL(kernel_tasks,SYS_kernel_tasks,"kernel_tasks",sys_kernel_tasks);
REGISTER_SYSCALL(uname,SYS_uname,"uname",sys_uname);
