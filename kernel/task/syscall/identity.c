/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<config.h>
#include<generated/build-info.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/uts.h>
#include <kernel/ns/capable.h>
#include<kernel/core/identity.h>
#include<kernel/core/system-state.h>

typedef struct user_utsname{
	char sysname[65];
	char nodename[65];
	char release[65];
	char version[65];
	char machine[65];
	char domainname[65];
}user_utsname;

// a thread of the kernel's own, with no process of a user's around it
#define USER_TASK_KERNEL 0x1

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

// name, len bytes at addr in the caller, NUL ended, for root to set to
static intn_t set_uts_name(bool domain,uintn_t addr,uintn_t len){
	char name[65]={0};
	task*t=task_current();
	mm_struct*mm=current_mm();
	uts_namespace*ns;
	int r;
	if (!t || !task_capable(t, NS_CAP_SYS_ADMIN))
		return -EPERM;
	if(len>=sizeof(name))return -EINVAL;
	if(!mm||(len&&mm_copy_from_user(mm,name,addr,len)!=0))return -EFAULT;
	name[len]=0;
	if(!(ns=uts_current()))return -ESRCH;
	if (!ns_capable(&ns->ns, NS_CAP_SYS_ADMIN)) {
		ns_put(&ns->ns);
		return -EPERM;
	}
	r=uts_set_name(ns,domain,name,len);
	ns_put(&ns->ns);
	if(!r)system_note_identity_change();
	return r==0?0:-r;
}

static intn_t sys_sethostname(uintn_t name,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return set_uts_name(false,name,len);
}

static intn_t sys_setdomainname(uintn_t name,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return set_uts_name(true,name,len);
}

void kernel_identity_get(kernel_identity*out){
	uts_namespace*ns;
#if defined(HAVE_cpu_context_aarch64)
	static const char machine[]="aarch64";
#elif defined(HAVE_cpu_context_arm)
	static const char machine[]="armv7l";
#elif defined(HAVE_cpu_context_x86_64)
	static const char machine[]="x86_64";
#else
	static const char machine[]="unknown";
#endif
	if(!out)return;
	memzero(out,sizeof(*out));
	strlcpy(out->sysname,"AuxiliaryOS",sizeof(out->sysname));
	strlcpy(out->release,CONFIG_VERSION,sizeof(out->release));
	strlcpy(out->version,CONFIG_BUILD_DATE,sizeof(out->version));
	strlcpy(out->machine,machine,sizeof(out->machine));
	strlcpy(out->build_id,CONFIG_BUILD_FQDN,sizeof(out->build_id));
	strlcpy(out->compiler,"GCC",sizeof(out->compiler));
	if(!(ns=uts_current()))return;
	spinlock_lock(&ns->lock);
	memcpy(out->nodename,ns->nodename,sizeof(out->nodename));
	spinlock_unlock(&ns->lock);
	ns_put(&ns->ns);
}

static intn_t sys_uname(uintn_t name,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	user_utsname info;
	mm_struct*mm=current_mm();
	uts_namespace*ns;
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
	if(!(ns=uts_current()))return -ESRCH;
	spinlock_lock(&ns->lock);
	memcpy(info.nodename,ns->nodename,sizeof(info.nodename));
	memcpy(info.domainname,ns->domainname,sizeof(info.domainname));
	spinlock_unlock(&ns->lock);
	ns_put(&ns->ns);
	return mm_copy_to_user(mm,name,&info,sizeof(info))==0?0:-EFAULT;
}

#define IPCBUS_TASK_LIMIT 4096

typedef struct ipcbus_task_info{
	int64_t pid,ppid,pgid,sid;
	task_state state;
	int32_t flags;
	char name[32];
}ipcbus_task_info;

typedef struct uts_property{
	enum{UTS_PROP_LITERAL,UTS_PROP_NODENAME,UTS_PROP_DOMAINNAME}kind;
	const char*value;
}uts_property;

static int uts_property_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	uts_property*p=priv;
	(void)read;
	uts_namespace*ns;
	char value[65];
	int r;
	if(p->kind==UTS_PROP_LITERAL)return ipcbus_write_string(w,p->value);
	if(!(ns=uts_current()))return -ESRCH;
	spinlock_lock(&ns->lock);
	memcpy(value,p->kind==UTS_PROP_NODENAME?ns->nodename:ns->domainname,
		sizeof(value));
	spinlock_unlock(&ns->lock);
	ns_put(&ns->ns);
	r=ipcbus_write_string(w,value);
	return r;
}

static int task_list(ipcbus_kcall*call,void*priv){
	ipcbus_task_info*info=NULL;
	list*item;
	ipcbus_writer w;
	const void*data;
	size_t len,used=0;
	int r,count;
	(void)priv;
	sched_lock_acquire();
	if((item=list_first(sched_tasks)))do{
		container_val(t,item,task,all);
		if(!t->is_idle)used++;
	}while((item=list_next(item)));
	sched_lock_release();
	if(used>IPCBUS_TASK_LIMIT)return -E2BIG;
	if(used&&unlikely(!(info=malloc(used*sizeof(*info)))))return -ENOMEM;
	count=0;
	sched_lock_acquire();
	if((item=list_first(sched_tasks)))do{
		container_val(t,item,task,all);
		if(t->is_idle)continue;
		info[count].pid=t->pid;
		info[count].ppid=t->ppid;
		info[count].pgid=t->pgid;
		info[count].sid=t->sid;
		info[count].state=t->state;
		info[count].flags=t->scope==TASK_KERN?USER_TASK_KERNEL:0;
		strlcpy(info[count].name,t->name?:"?",sizeof(info[count].name));
		count++;
		if((size_t)count>=used)break;
	}while((item=list_next(item)));
	sched_lock_release();
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"tasks");
	ipcbus_write_array_begin(&w);
	for(int i=0;i<count;i++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,info[i].pid);
		ipcbus_write_key(&w,"ppid");ipcbus_write_int(&w,info[i].ppid);
		ipcbus_write_key(&w,"pgid");ipcbus_write_int(&w,info[i].pgid);
		ipcbus_write_key(&w,"sid");ipcbus_write_int(&w,info[i].sid);
		ipcbus_write_key(&w,"state");ipcbus_write_int(&w,info[i].state);
		ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,info[i].flags);
		ipcbus_write_key(&w,"name");ipcbus_write_string(&w,info[i].name);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	free(info);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:count;
}

static int identity_ipcbus_init(void){
	static uts_property hostname={.kind=UTS_PROP_NODENAME};
	static uts_property domainname={.kind=UTS_PROP_DOMAINNAME};
	static uts_property sysname={.value="AuxiliaryOS"};
	static uts_property release={.value=CONFIG_VERSION};
	static uts_property version={.value=CONFIG_BUILD_DATE};
#if defined(HAVE_cpu_context_aarch64)
	static uts_property machine={.value="aarch64"};
#elif defined(HAVE_cpu_context_arm)
	static uts_property machine={.value="armv7l"};
#elif defined(HAVE_cpu_context_x86_64)
	static uts_property machine={.value="x86_64"};
#else
	static uts_property machine={.value="unknown"};
#endif
	struct{
		const char*name;
		uts_property*property;
	}properties[]={
		{"Sysname",&sysname},{"Nodename",&hostname},{"Release",&release},
		{"Version",&version},{"Machine",&machine},{"Domainname",&domainname},
	};
	ipcbus_kproperty*prop;
	ipcbus_kmethod*method;
	int r;
	for(size_t i=0;i<ARRAY_SIZE(properties);i++)if((r=ipcbus_kproperty_create_lazy(
		"/kernel/system",properties[i].name,IPCBUS_PROP_READONLY,
		0444,NULL,uts_property_read,properties[i].property,&prop
	)))log_error("register /kernel/system %s failed: %s",properties[i].name,strerror(r));
	r=ipcbus_kmethod_create_group("/kernel/task","List",0,0,0555,task_list,NULL,&method);
	if(r)
		log_error("register /kernel/task List failed: %s",strerror(r));
	return 0;
}
REGISTER_TASK_INIT(identity_ipcbus_init);

REGISTER_SYSCALL(uname,SYS_uname,"uname",sys_uname);
REGISTER_SYSCALL(sethostname,SYS_sethostname,"sethostname",sys_sethostname);
REGISTER_SYSCALL(setdomainname,SYS_setdomainname,"setdomainname",sys_setdomainname);
