/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mount-objects"
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<sys/stat.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/mount-generation.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/memory.h>
#include<kernel/ns/mnt.h>
#include <kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>

#define MOUNTS_PATH "/kernel/mounts"

enum{
	MOUNTS_PROP_SCHEMA_VERSION,MOUNTS_PROP_CAPABILITIES,
};

enum{
	MOUNT_NS_PROP_INSTANCE,MOUNT_NS_PROP_GENERATION,
	MOUNT_NS_PROP_ENTRIES,MOUNT_NS_PROP_CAPABILITIES,
};

typedef struct mount_ns_view{
	kobject_bus*bus;
	uint64_t id,instance;
	/* The work has not published its lasting properties yet. */
	bool fresh;
	struct mount_ns_view*next;
}mount_ns_view;

static mount_ns_view*mount_ns_views;
static mutex mount_ns_views_lock=mutex_initiator("mount-objects");
static kobject_bus*mounts_root_bus;
static bool mount_objects_ready;

static mount_ns_view*mount_ns_view_find_locked(uint64_t id){
	for(mount_ns_view*view=mount_ns_views;view;view=view->next)
		if(view->id==id)return view;
	return NULL;
}

static void mount_objects_sync(void);

static int mount_ns_records(
	uint64_t id,filesystem_mount_record**out,size_t*count
){
	filesystem_mount_record*rows=NULL;
	size_t initial,written,total;
	int r;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		initial=written=total=0;
		CHKRET(filesystem_mount_namespace_snapshot(id,NULL,0,&written,&initial));
		if(initial>SIZE_MAX/sizeof(*rows))RET(EOVERFLOW);
		if(initial){
			rows=kvmalloc(initial*sizeof(*rows));
			if(unlikely(!rows))RET(ENOMEM);
		}
		r=filesystem_mount_namespace_snapshot(id,rows,initial,&written,&total);
		if(unlikely(r!=0)){
			kvfree(rows);
			RET(r);
		}
		if(total<=initial){
			*out=rows,*count=written;
			return 0;
		}
		kvfree(rows),rows=NULL;
	}
	RET(EAGAIN);
}

static void mount_write_options(
	ipcbus_writer*w,uint64_t flags,const char*extra
){
	char token[FILE_PATH_MAX];
	size_t count=filesystem_mount_option_count(flags,extra);
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++){
		if(filesystem_mount_option(flags,extra,i,token,sizeof(token)))break;
		ipcbus_write_string(w,token);
	}
	ipcbus_write_array_end(w);
}

static void mount_write_entry(ipcbus_writer*w,const filesystem_mount_record*m){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"mount_id");ipcbus_write_int(w,m->mount_id);
	ipcbus_write_key(w,"parent_id");ipcbus_write_int(w,m->parent_id);
	ipcbus_write_key(w,"major");ipcbus_write_int(w,major(m->dev));
	ipcbus_write_key(w,"minor");ipcbus_write_int(w,minor(m->dev));
	ipcbus_write_key(w,"root");ipcbus_write_string(w,m->root);
	ipcbus_write_key(w,"mountpoint");ipcbus_write_string(w,m->target);
	ipcbus_write_key(w,"options");mount_write_options(w,m->flags,NULL);
	ipcbus_write_key(w,"optional_fields");ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"fs_type");ipcbus_write_string(w,m->type);
	ipcbus_write_key(w,"source");ipcbus_write_string(w,m->source);
	ipcbus_write_key(w,"super_options");
	mount_write_options(w,m->flags,m->options);
	ipcbus_write_map_end(w);
}

static int mount_ns_write_entries(
	ipcbus_writer*w,filesystem_mount_record*rows,size_t count
){
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)mount_write_entry(w,&rows[i]);
	ipcbus_write_array_end(w);
	return 0;
}

static int mount_ns_caller(const ipcbus_kread*read,uint64_t id){
	task*t;
	uint64_t ns;
	int r;
	if(!read||read->kernel||!read->pid)return 0;
	if(!(t=task_find_get(read->pid)))RET(ESRCH);
	r=filesystem_mount_namespace_of_task(t->pid,t->start_ns,&ns);
	task_put(t);
	if(r)return r;
	return ns==id?0:EACCES;
}

static int mount_ns_write_instance(ipcbus_writer*w,mount_ns_view*ns){
	return ipcbus_write_int(w,ns->instance);
}

static int mount_ns_write_generation(ipcbus_writer*w,mount_ns_view*ns){
	return ipcbus_write_int(w,filesystem_mount_namespace_generation(ns->id));
}

static int mount_ns_write_entries_property(
	ipcbus_writer*w,const ipcbus_kread*read,mount_ns_view*ns
){
	filesystem_mount_record*rows=NULL;
	size_t count=0,bytes=0;
	int r=mount_ns_caller(read,ns->id);
	if(r)return r;
	if((r=mount_ns_records(ns->id,&rows,&count))!=0)return r;
	ipcbus_writer measure;
	const void*data;
	size_t len;
	ipcbus_writer_init(&measure,NULL,0);
	mount_ns_write_entries(&measure,rows,count);
	if(!ipcbus_writer_finish(&measure,&data,&len))bytes=len;
	ipcbus_writer_fini(&measure);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,filesystem_mount_namespace_generation(ns->id));
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,bytes);
	ipcbus_write_map_end(w);
	kvfree(rows);
	return 0;
}

static void mount_ns_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={
		"Instance","Generation","Capabilities","Entries",
	};
	static const char*const methods[]={"Snapshot"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int mount_ns_property_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id
){
	mount_ns_view*ns=data;
	int r;
	switch(id){
		case MOUNT_NS_PROP_INSTANCE:
			if((r=mount_ns_caller(read,ns->id)))return r;
			return mount_ns_write_instance(w,ns);
		case MOUNT_NS_PROP_GENERATION:
			if((r=mount_ns_caller(read,ns->id)))return r;
			return mount_ns_write_generation(w,ns);
		case MOUNT_NS_PROP_ENTRIES:return mount_ns_write_entries_property(w,read,ns);
		case MOUNT_NS_PROP_CAPABILITIES:mount_ns_write_capabilities(w);return 0;
		default:return EINVAL;
	}
}

static int mount_ns_request_generation(ipcbus_view request,uint64_t*out){
	ipcbus_view v=ipcbus_view_get(request,"generation");
	int64_t value;
	if(!v.at||ipcbus_view_is_null(v))return 0;
	if(!ipcbus_view_int(v,&value)||value<0)return -EINVAL;
	*out=(uint64_t)value;
	return 1;
}

static int mount_ns_snapshot(ipcbus_kcall*call,void*data){
	mount_ns_view*ns=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	uint64_t wanted=0;
	int have=0;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key)return -EINVAL;
		if(!strcmp(key,"property"))continue;
		if(!strcmp(key,"generation")){have=mount_ns_request_generation(request,&wanted);continue;}
		return -EINVAL;
	}
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property)return -EINVAL;
	if(strcmp(property,"Entries"))return -ENOENT;
	if(have<0)return have;
	ipcbus_kread read={0};
	ipcbus_kcall_sender(call,&read.pid,&read.tgid,NULL);
	ipcbus_kcall_creds(call,&read.uid,&read.gid);
	read.kernel=!read.pid;
	int r=mount_ns_caller(&read,ns->id);
	if(r)return -r;
	uint64_t generation=filesystem_mount_namespace_generation(ns->id);
	if(have&&wanted!=generation)return -EAGAIN;
	filesystem_mount_record*rows=NULL;
	size_t count=0;
	if((r=mount_ns_records(ns->id,&rows,&count))!=0)return -r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	mount_ns_write_entries(&w,rows,count);
	kvfree(rows);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static const kobject_bus_property mount_ns_properties[]={
#define PROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=0444,.lazy=true,.get_cred=mount_ns_property_read}
	PROP("Instance",INTEGER,MOUNT_NS_PROP_INSTANCE),
	PROP("Generation",INTEGER,MOUNT_NS_PROP_GENERATION),
	PROP("Entries",MAP,MOUNT_NS_PROP_ENTRIES),
	PROP("Capabilities",MAP,MOUNT_NS_PROP_CAPABILITIES),
};
static const kobject_bus_method mount_ns_methods[]={
	{.name="Snapshot",.call=mount_ns_snapshot,.mode=0555,.group=0},
};
static const kobject_bus_desc mount_ns_desc={
	.properties=mount_ns_properties,.nproperties=ARRAY_SIZE(mount_ns_properties),
	.methods=mount_ns_methods,.nmethods=ARRAY_SIZE(mount_ns_methods),
};

static int mounts_write_schema(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	(void)id;
	return ipcbus_write_int(w,1);
}

static void mounts_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={"SchemaVersion","Capabilities"};
	static const char*const methods[]={"ForTask","Self"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int mounts_property_read(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	switch(id){
		case MOUNTS_PROP_SCHEMA_VERSION:return mounts_write_schema(w,NULL,id);
		case MOUNTS_PROP_CAPABILITIES:mounts_write_capabilities(w);return 0;
		default:return EINVAL;
	}
}

static int mounts_reply_namespace(ipcbus_kcall*call,uint64_t id){
	char name[32],path[IPCBUS_PATH_MAX];
	mount_objects_sync();
	uint64_t instance=filesystem_mount_namespace_instance(id);
	if(!instance)return -ENODEV;
	snprintf(name,sizeof(name),"%llu",(unsigned long long)id);
	int r=kobject_bus_path(path,sizeof(path),MOUNTS_PATH,name);
	if(r)return -r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int mounts_for_task(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t pid,start;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"pid")&&strcmp(key,"start_ns")))return -EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(request,"pid"),&pid)||pid<=0)return -EINVAL;
	if(!ipcbus_view_int(ipcbus_view_get(request,"start_ns"),&start)||start<=0)return -EINVAL;
	task*t=task_find_start((pid_t)pid,(uint64_t)start);
	if(!t)return -ESRCH;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	bool allowed=filesystem_mount_namespace_may_read(
		t,uid,ipcbus_kcall_capable(call,NS_CAP_SYS_PTRACE));
	task_put(t);
	if(!allowed)return -EACCES;
	uint64_t id;
	int r=filesystem_mount_namespace_of_task((pid_t)pid,(uint64_t)start,&id);
	if(r)return -r;
	return mounts_reply_namespace(call,id);
}

static int mounts_self(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(request.at&&!ipcbus_view_is_null(request)){
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request))
			return -EINVAL;
	}
	pid_t pid;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	task*t=pid>0?task_find_get(pid):task_get(task_current());
	if(!t)return -ESRCH;
	task_put(t);
	return mounts_reply_namespace(call,filesystem_mount_namespace_current());
}

static const kobject_bus_property mounts_properties[]={
#define MPROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=0444,.lazy=true,.get=mounts_property_read}
	MPROP("SchemaVersion",INTEGER,MOUNTS_PROP_SCHEMA_VERSION),
	MPROP("Capabilities",MAP,MOUNTS_PROP_CAPABILITIES),
};
static const kobject_bus_method mounts_methods[]={
	{.name="ForTask",.call=mounts_for_task,.mode=0555,.group=0},
	{.name="Self",.call=mounts_self,.mode=0555,.group=0},
};
static const kobject_bus_desc mounts_desc={
	.properties=mounts_properties,.nproperties=ARRAY_SIZE(mounts_properties),
	.methods=mounts_methods,.nmethods=ARRAY_SIZE(mounts_methods),
};

static int mount_ns_view_register_locked(uint64_t id){
	mount_ns_view*view;
	char name[32],path[IPCBUS_PATH_MAX];
	uint64_t instance=filesystem_mount_namespace_instance(id);
	int r;
	if(!instance)return ENODEV;
	if(!(view=zalloc(sizeof(*view))))return ENOMEM;
	view->id=id;
	view->instance=instance;
	view->fresh=true;
	snprintf(name,sizeof(name),"%llu",(unsigned long long)id);
	if((r=kobject_bus_path(path,sizeof(path),MOUNTS_PATH,name))||
	   (r=kobject_bus_register(path,&mount_ns_desc,view,&view->bus))){
		free(view);
		return r;
	}
	view->next=mount_ns_views;
	mount_ns_views=view;
	return 0;
}

static bool mount_ns_views_add_locked(mnt_namespace**list,size_t count){
	bool added=false;
	for(size_t i=0;i<count;i++){
		uint64_t id=list[i]->ns.instance;
		if(mount_ns_view_find_locked(id))continue;
		int r=mount_ns_view_register_locked(id);
		if(r)log_warn("mount objects: namespace %llu: %s",
			(unsigned long long)id,strerror(r));
		else added=true;
	}
	return added;
}

static mount_ns_view*mount_ns_views_reap_locked(mnt_namespace**list,size_t count){
	mount_ns_view*dead=NULL;
	for(mount_ns_view**pp=&mount_ns_views;*pp;){
		mount_ns_view*view=*pp;
		bool live=false;
		for(size_t i=0;i<count;i++)
			if(list[i]->ns.instance==view->id){live=true;break;}
		if(live){pp=&view->next;continue;}
		*pp=view->next;
		view->next=dead;
		dead=view;
	}
	return dead;
}

static void mount_ns_list_free(mnt_namespace**list,size_t count){
	for(size_t i=0;i<count;i++)ns_put(&list[i]->ns);
	free(list);
}

/*
 * Refreshing and unregistering a view wait where a handoff may freeze this
 * worker, so both run without the lock. Only this work takes views off the
 * list, and others add at its head: those it found stay there meanwhile.
 */
static void mount_objects_workfn(work_struct*work){
	mount_ns_view*views,*dead;
	mnt_namespace**list=NULL;
	size_t count=0;
	(void)work;
	if(mnt_ns_snapshot(&list,&count))return;
	mutex_lock_uninterruptible(&mount_ns_views_lock);
	(void)mount_ns_views_add_locked(list,count);
	dead=mount_ns_views_reap_locked(list,count);
	views=mount_ns_views;
	mutex_unlock(&mount_ns_views_lock);
	mount_ns_list_free(list,count);
	while(dead){
		mount_ns_view*view=dead;
		dead=view->next;
		kobject_bus_unregister(view->bus);
		free(view);
	}
	for(mount_ns_view*view=views;view;view=view->next){
		if(view->fresh){
			(void)kobject_bus_update(view->bus,MOUNT_NS_PROP_INSTANCE);
			(void)kobject_bus_update(view->bus,MOUNT_NS_PROP_CAPABILITIES);
			view->fresh=false;
		}
		(void)kobject_bus_update(view->bus,MOUNT_NS_PROP_GENERATION);
		(void)kobject_bus_update(view->bus,MOUNT_NS_PROP_ENTRIES);
	}
}
static DECLARE_WORK(mount_objects_work,mount_objects_workfn);

/* Every namespace there is has its view on return; the work refreshes them. */
static void mount_objects_sync(void){
	mnt_namespace**list=NULL;
	size_t count=0;
	if(!mount_objects_ready)return;
	if(mnt_ns_snapshot(&list,&count))return;
	mutex_lock_uninterruptible(&mount_ns_views_lock);
	bool added=mount_ns_views_add_locked(list,count);
	mutex_unlock(&mount_ns_views_lock);
	mount_ns_list_free(list,count);
	if(added)(void)queue_work(system_wq,&mount_objects_work);
}

/* Mounting says so with the path lock held, and must not wait here either. */
static void mount_objects_changed(void){
	mount_objects_sync();
	if(mount_objects_ready)(void)queue_work(system_wq,&mount_objects_work);
}
REGISTER_MOUNT_OBSERVER(mount_objects_changed);

static void mount_objects_init(void){
	if(kobject_bus_register(MOUNTS_PATH,&mounts_desc,NULL,&mounts_root_bus)){
		log_error("mount objects: cannot register root");
		return;
	}
	mount_objects_ready=true;
	(void)kobject_bus_update(mounts_root_bus,MOUNTS_PROP_SCHEMA_VERSION);
	(void)kobject_bus_update(mounts_root_bus,MOUNTS_PROP_CAPABILITIES);
	mount_objects_sync();
}
REGISTER_TASK_INIT(mount_objects_init);
