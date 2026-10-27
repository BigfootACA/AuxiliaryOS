/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<config.h>
#include<string.h>
#include<libfdt.h>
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
	// USER_TASK_*
	int32_t flags;
	char name[32];
}user_task_info;

// a thread of the kernel's own, with no process of a user's around it
#define USER_TASK_KERNEL 0x1

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

/*
 * The host's name and its NIS domain, as uname tells them and root sets
 * them with sethostname and setdomainname; "localhost" and "(none)" until
 * then, as on Linux before anyone sets them.
 */
static spinlock uts_lock=spinlock_initiator;
static char uts_hostname[65]="localhost";
static char uts_domainname[65]="(none)";

// name, len bytes at addr in the caller, NUL ended, for root to set to
static intn_t set_uts_name(char*to,uintn_t addr,uintn_t len){
	// zeroed whole, as uname hands every byte of it to anyone
	char name[sizeof(uts_hostname)]={0};
	task*t=task_current();
	mm_struct*mm=current_mm();
	if(!t||t->euid)return -EPERM;
	if(len>=sizeof(name))return -EINVAL;
	if(!mm||(len&&mm_copy_from_user(mm,name,addr,len)!=0))return -EFAULT;
	name[len]=0;
	spinlock_lock(&uts_lock);
	memcpy(to,name,sizeof(name));
	spinlock_unlock(&uts_lock);
	return 0;
}

/* The default host name is the board's first compatible, "vendor,board" as "vendor-board". */
static void uts_hostname_from_fdt(void){
	char name[sizeof(uts_hostname)]={0};
	const char*compatible;
	int root,length;
	if(!fdt_virt_address||(root=fdt_path_offset(fdt_virt_address,"/"))<0)return;
	compatible=fdt_stringlist_get(fdt_virt_address,root,"compatible",0,&length);
	if(!compatible||length<=0)return;
	strlcpy(name,compatible,sizeof(name));
	for(char*c=name;*c;c++)if(*c==',')*c='-';
	spinlock_lock(&uts_lock);
	memcpy(uts_hostname,name,sizeof(uts_hostname));
	spinlock_unlock(&uts_lock);
}

REGISTER_TASK_INIT(uts_hostname_from_fdt);

static intn_t sys_sethostname(uintn_t name,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return set_uts_name(uts_hostname,name,len);
}

static intn_t sys_setdomainname(uintn_t name,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return set_uts_name(uts_domainname,name,len);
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
#elif defined(HAVE_cpu_context_x86_64)
	static const char machine[]="x86_64";
#else
	static const char machine[]="unknown";
#endif
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!name)return -EFAULT;
	memzero(&info,sizeof(info));
	strlcpy(info.sysname,"AuxiliaryOS",sizeof(info.sysname));
	strlcpy(info.release,CONFIG_VERSION,sizeof(info.release));
	strlcpy(info.version,CONFIG_BUILD_DATE,sizeof(info.version));
	strlcpy(info.machine,machine,sizeof(info.machine));
	spinlock_lock(&uts_lock);
	memcpy(info.nodename,uts_hostname,sizeof(info.nodename));
	memcpy(info.domainname,uts_domainname,sizeof(info.domainname));
	spinlock_unlock(&uts_lock);
	return mm_copy_to_user(mm,name,&info,sizeof(info))==0?0:-EFAULT;
}

static intn_t sys_kernel_tasks(uintn_t buf,uintn_t count,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	list*item;
	size_t used=0,tasks=0,capacity;
	user_task_info*info;
	mm_struct*mm=current_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!buf||!count)return 0;
	/*
	 * Room for as many as there are, however many the caller has room for:
	 * no more is taken from the kernel than the tasks there are. One that
	 * comes meanwhile may not fit, and a caller whose table came back full
	 * asks again with a larger one.
	 */
	sched_lock_acquire();
	if((item=list_first(sched_tasks)))do{
		container_val(t,item,task,all);
		if(!t->is_idle)tasks++;
	}while((item=list_next(item)));
	sched_lock_release();
	if(!(capacity=MIN((size_t)count,tasks)))return 0;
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
		info[used].flags=current->scope==TASK_KERN?USER_TASK_KERNEL:0;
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
REGISTER_SYSCALL(sethostname,SYS_sethostname,"sethostname",sys_sethostname);
REGISTER_SYSCALL(setdomainname,SYS_setdomainname,"setdomainname",sys_setdomainname);
