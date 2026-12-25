/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/ns/capable.h>
#include"cgroup-private.h"
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>

#define CGROUP_BUS_PATH "/kernel/cgroup"
#define CGROUP_PATH_MAX CGROUP_IDENTITY_PATH_MAX

static cgroup*cgroup_lookup(const char*path){
	char copy[CGROUP_PATH_MAX];
	cgroup*cg=&cgroup_root;
	size_t length;
	if(!path||path[0]!='/'||(length=strlen(path))>=sizeof(copy))return NULL;
	memcpy(copy,path,length+1);
	spinlock_lock(&cgroup_lock);
	for(char*name=copy;*name&&cg;){
		while(*name=='/')name++;
		if(!*name)break;
		char*end=strchr(name,'/');
		if(end)*end=0;
		if(!name[0]||!strcmp(name,".")||!strcmp(name,"..")){
			cg=NULL;
			break;
		}
		cgroup*child=cgroup_child_locked(cg,name);
		if(!child){cg=NULL;break;}
		cg=child;
		if(end)name=end+1;
		else break;
	}
	if(cg)cgroup_get_locked(cg);
	spinlock_unlock(&cgroup_lock);
	return cg;
}

static bool objects_ready;
static mutex objects_lock=mutex_initiator("cgroup-ipcbus-objects");
static ipcbus_kchannel*events;
static uint64_t event_generation;

void cgroup_ipcbus_events(void){
	ipcbus_kchannel*channel=__atomic_load_n(&events,__ATOMIC_ACQUIRE);
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t generation;
	if(!channel)return;
	generation=__atomic_add_fetch(&event_generation,1,__ATOMIC_ACQ_REL);
	if(!generation)generation=event_generation=1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(channel,data,length);
	ipcbus_writer_fini(&w);
}

static int cgroup_root_only(ipcbus_kcall*call){
	return ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN)?0:EACCES;
}

static int cgroup_write_group(ipcbus_kcall*call,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"group");
	ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r;
}

static int cgroup_self(ipcbus_kcall*call,void*priv){
	char path[CGROUP_PATH_MAX];
	task*t=task_current();
	int r;
	(void)priv;
	if(!t)return -ESRCH;
	if((r=cgroup_task_path(t,path,sizeof(path))))return -r;
	return -cgroup_write_group(call,path);
}

static int cgroup_create(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*parent=ipcbus_view_string(ipcbus_view_get(request,"parent"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	cgroup*parent_cg,*cg=NULL;
	char path[CGROUP_PATH_MAX];
	int r;
	(void)priv;
	r = cgroup_root_only(call);
	if (r)
		return -r;
	if(!name||!name[0])return -EINVAL;
	if(!(parent_cg=cgroup_lookup(parent?:"/")))return -ENOENT;
	r=cgroup_mkdir(parent_cg,name,&cg,NULL);
	cgroup_put(parent_cg);
	if(r)return -r;
	r=cgroup_path(cg,path,sizeof(path));
	cgroup_put(cg);
	if(r)return -r;
	return -cgroup_write_group(call,path);
}

static int cgroup_join(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path=ipcbus_view_string(ipcbus_view_get(request,"group"),NULL);
	int64_t pid=0;
	task*t=task_current();
	cgroup*cg;
	int r;
	(void)priv;
	r = cgroup_root_only(call);
	if (r)
		return -r;
	if(ipcbus_view_get(request,"pid").at&&
	   !ipcbus_view_int(ipcbus_view_get(request,"pid"),&pid))
		return -EINVAL;
	if(!pid&&t)pid=t->tgid;
	if(pid<=0)return -EINVAL;
	if(!(cg=cgroup_lookup(path)))return -ENOENT;
	r=cgroup_attach(cg,(pid_t)pid,false,NULL);
	cgroup_put(cg);
	return -r;
}

static int cgroup_signal_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path=ipcbus_view_string(ipcbus_view_get(request,"group"),NULL);
	int64_t signal;
	cgroup*cg;
	int r;
	(void)priv;
	r = cgroup_root_only(call);
	if (r)
		return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"signal"),&signal)||
	   signal<1||signal>=NSIG)return -EINVAL;
	if(!(cg=cgroup_lookup(path)))return -ENOENT;
	r=cgroup_signal(cg,(int)signal,NULL);
	cgroup_put(cg);
	return -r;
}

static int cgroup_state(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path=ipcbus_view_string(ipcbus_view_get(request,"group"),NULL);
	ipcbus_writer w;
	const void*data;
	size_t length;
	cgroup*cg;
	bool populated;
	size_t tasks;
	int r;
	(void)priv;
	r = cgroup_root_only(call);
	if (r)
		return -r;
	if(!(cg=cgroup_lookup(path)))return -ENOENT;
	spinlock_lock(&cgroup_lock);
	populated=!!cg->populated;
	tasks=cg->tasks;
	spinlock_unlock(&cgroup_lock);
	cgroup_put(cg);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"populated");
	ipcbus_write_bool(&w,populated);
	ipcbus_write_key(&w,"tasks");
	ipcbus_write_int(&w,MIN(tasks,(size_t)INT64_MAX));
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return -r;
}

static int cgroup_remove(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*path=ipcbus_view_string(ipcbus_view_get(request,"group"),NULL);
	cgroup*cg;
	int r;
	(void)priv;
	r = cgroup_root_only(call);
	if (r)
		return -r;
	if(!(cg=cgroup_lookup(path)))return -ENOENT;
	r=cgroup_rmdir(cg,NULL);
	cgroup_put(cg);
	return -r;
}

static int cgroup_objects_init(void){
	static const struct{const char*name;ipcbus_kmethod_fn fn;}methods[]={
		{"Self",cgroup_self},
		{"Create",cgroup_create},
		{"Join",cgroup_join},
		{"Signal",cgroup_signal_call},
		{"State",cgroup_state},
		{"Remove",cgroup_remove},
	};
	ipcbus_kmethod*created[ARRAY_SIZE(methods)]={0};
	ipcbus_kchannel*channel=NULL;
	int r=0;
	mutex_lock_uninterruptible(&objects_lock);
	if(objects_ready){mutex_unlock(&objects_lock);return 0;}
	for(size_t i=0;i<ARRAY_SIZE(methods)&&!r;i++)
		r=ipcbus_kmethod_create_group(CGROUP_BUS_PATH,methods[i].name,0,0,
			!strcmp(methods[i].name,"Self")?0555:0500,methods[i].fn,NULL,&created[i]);
	if(!r)r=ipcbus_kchannel_create(CGROUP_BUS_PATH,"Events",&channel);
	if(!r)r=ipcbus_kchannel_set_perm(channel,0,0,0444,NULL,0);
	if(r){
		log_error("cgroup ipcbus: %s",strerror(r));
		ipcbus_kchannel_destroy(channel);
		for(size_t i=0;i<ARRAY_SIZE(created);i++)
			ipcbus_kmethod_destroy(created[i]);
	}else{
		__atomic_store_n(&events,channel,__ATOMIC_RELEASE);
		objects_ready=true;
	}
	mutex_unlock(&objects_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(cgroup,CGROUP_BUS_PATH,cgroup_objects_init);
