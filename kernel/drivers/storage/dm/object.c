#define TAG "dm-default-key-object"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/storage/block.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"dm-internal.h"

#define DM_DEFAULT_KEY_PATH "/kernel/storage/default-key"

typedef struct dm_default_key_lease{
	dm_default_key_binding binding;
	dm_default_key_state state;
}dm_default_key_lease;

static dm_default_key_lease leases[DM_DEVICES_MAX];
static uint64_t next_handle=1;
static mutex lease_lock=mutex_initiator("dm-default-key-leases");
static kobject_bus*object_bus;
static void dm_object_workfn(work_struct*work);
static DECLARE_WORK(dm_object_work,dm_object_workfn);

static void dm_write_state(ipcbus_writer*w,const dm_default_key_state*state){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,state->name);
	ipcbus_write_key(w,"backing");ipcbus_write_string(w,state->backing);
	ipcbus_write_key(w,"backing_start");ipcbus_write_int(w,state->backing_start);
	ipcbus_write_key(w,"start");ipcbus_write_int(w,state->start);
	ipcbus_write_key(w,"length");ipcbus_write_int(w,state->length);
	ipcbus_write_key(w,"offset");ipcbus_write_int(w,state->offset);
	ipcbus_write_key(w,"iv_offset");ipcbus_write_int(w,state->params.iv_offset);
	ipcbus_write_key(w,"dun_start");ipcbus_write_int(w,state->params.dun_start);
	ipcbus_write_key(w,"sector_size");ipcbus_write_int(w,state->params.sector_size);
	ipcbus_write_key(w,"detached");ipcbus_write_bool(w,state->detached);
	ipcbus_write_key(w,"handle");
	if(state->detached)ipcbus_write_int(w,state->handle);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static int dm_write_states(ipcbus_writer*w,void*data,unsigned id){
	dm_default_key_state*states;
	size_t count;
	(void)data;(void)id;
	if(!(states=calloc(DM_DEVICES_MAX,sizeof(*states))))return ENOMEM;
	mutex_lock_uninterruptible(&lease_lock);
	count=dm_default_key_states(states,DM_DEVICES_MAX);
	ipcbus_write_array_begin(w);
	for(size_t index=0;index<count&&index<DM_DEVICES_MAX;index++)dm_write_state(w,&states[index]);
	for(size_t index=0;index<DM_DEVICES_MAX;index++)
		if(leases[index].binding.valid)dm_write_state(w,&leases[index].state);
	ipcbus_write_array_end(w);
	mutex_unlock(&lease_lock);
	free(states);
	return w->error;
}

static int dm_root(ipcbus_kcall*call,ipcbus_view*request){
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return EPERM;
	*request=ipcbus_kcall_request(call);
	return ipcbus_view_type(*request)==IPCBUS_TYPE_MAP?0:EINVAL;
}

static bool dm_number(ipcbus_view request,const char*name,uint64_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(request,name),&number)||number<0)return false;
	*value=(uint64_t)number;
	return true;
}

static bool dm_fields(ipcbus_view request,const char*const*names,size_t count){
	for(size_t index=0;index<ipcbus_view_count(request);index++){
		const char*key=ipcbus_view_key_at(request,index,NULL);
		bool found=false;
		if(!key)return false;
		for(size_t field=0;field<count;field++)if(!strcmp(key,names[field])){found=true;break;}
		if(!found)return false;
	}
	return true;
}

static dm_default_key_lease*dm_find_lease(uint64_t handle){
	for(size_t index=0;index<DM_DEVICES_MAX;index++)
		if(leases[index].binding.valid&&leases[index].state.handle==handle)return &leases[index];
	return NULL;
}

static int dm_reply_stage(ipcbus_kcall*call,uint64_t handle){
	ipcbus_writer writer;
	const void*data;
	size_t size;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,handle);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&size);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,size,NULL,0);
	ipcbus_writer_fini(&writer);
	return r;
}

static int dm_detach_method(ipcbus_kcall*call,void*data){
	static const char*const fields[]={"name"};
	ipcbus_view request;
	dm_default_key_lease*lease=NULL;
	const char*name;
	uint64_t handle;
	int r=dm_root(call,&request);
	(void)data;
	if(r)return -r;
	if(!dm_fields(request,fields,ARRAY_SIZE(fields)))return -EINVAL;
	name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	if(!name||!*name)return -EINVAL;
	mutex_lock_uninterruptible(&lease_lock);
	for(size_t index=0;index<DM_DEVICES_MAX;index++)
		if(!leases[index].binding.valid){lease=&leases[index];break;}
	if(!lease||!next_handle||next_handle>INT64_MAX){r=ENOSPC;goto out;}
	handle=next_handle++;
	if((r=dm_reply_stage(call,handle))!=0)goto out;
	if((r=dm_default_key_detach_name(name,&lease->binding,&lease->state))!=0){
		ipcbus_kcall_reply_discard(call);
		goto out;
	}
	lease->state.detached=true;lease->state.handle=handle;
	ipcbus_kcall_reply_commit(call);
out:
	mutex_unlock(&lease_lock);
	if(!r)dm_default_key_object_changed();
	return r?-r:0;
}

static int dm_rebind_method(ipcbus_kcall*call,void*data){
	static const char*const fields[]={"handle","backing","start","length","offset","iv_offset","dun_start"};
	ipcbus_view request;
	dm_default_key_lease*lease;
	dm_default_key_params params;
	gendisk*device,*mapped;
	const char*backing;
	uint64_t handle,start,length,offset,iv,dun;
	int r=dm_root(call,&request);
	(void)data;
	if(r)return -r;
	if(!dm_fields(request,fields,ARRAY_SIZE(fields)))return -EINVAL;
	backing=ipcbus_view_string(ipcbus_view_get(request,"backing"),NULL);
	if(!backing||!dm_number(request,"handle",&handle)||!dm_number(request,"start",&start)||
		!dm_number(request,"length",&length)||!dm_number(request,"offset",&offset)||
		!dm_number(request,"iv_offset",&iv)||!dm_number(request,"dun_start",&dun))return -EINVAL;
	mutex_lock_uninterruptible(&lease_lock);
	if(!(lease=dm_find_lease(handle))){r=ESTALE;goto out;}
	if(!(device=blk_disk_get_by_name(backing))){r=ENODEV;goto out;}
	params=lease->binding.params;params.iv_offset=iv;params.dun_start=dun;
	if((r=dm_reply_stage(call,handle))!=0){blk_disk_put(device);goto out;}
	r=dm_default_key_rebind(&lease->binding,device,start,length,offset,&params,lease->binding.key,&mapped);
	if(r){ipcbus_kcall_reply_discard(call);blk_disk_put(device);}
	else ipcbus_kcall_reply_commit(call);
out:
	mutex_unlock(&lease_lock);
	if(!r)dm_default_key_object_changed();
	return r?-r:0;
}

static int dm_resize_method(ipcbus_kcall*call,void*data){
	static const char*const fields[]={"name","length"};
	ipcbus_view request;
	gendisk*disk;
	const char*name;
	uint64_t length;
	int r=dm_root(call,&request);
	(void)data;
	if(r)return -r;
	if(!dm_fields(request,fields,ARRAY_SIZE(fields)))return -EINVAL;
	name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	if(!name||!dm_number(request,"length",&length))return -EINVAL;
	if(!(disk=blk_disk_get_by_name(name)))return -ENODEV;
	r=dm_default_key_resize(disk,length);
	blk_disk_put(disk);
	return r?-r:0;
}

static int dm_inspect_method(ipcbus_kcall*call,void*data){
	ipcbus_view request;
	ipcbus_writer writer;
	const void*value;
	size_t size;
	int r=dm_root(call,&request);
	(void)data;
	if(r)return -r;
	if(ipcbus_view_count(request))return -EINVAL;
	ipcbus_writer_init(&writer,NULL,0);
	r=dm_write_states(&writer,NULL,0);
	if(!r)r=ipcbus_writer_finish(&writer,&value,&size);
	if(!r)r=ipcbus_kcall_reply(call,value,size);
	ipcbus_writer_fini(&writer);
	return r?-r:0;
}

static const kobject_bus_property dm_properties[]={
	{.name="State",.type=IPCBUS_TYPE_ARRAY,.id=0,.mode=0400,.lazy=true,.get=dm_write_states},
};
static const kobject_bus_method dm_methods[]={
	{.name="Inspect",.call=dm_inspect_method,.mode=0500},
	{.name="Detach",.call=dm_detach_method,.mode=0500},
	{.name="Rebind",.call=dm_rebind_method,.mode=0500},
	{.name="Resize",.call=dm_resize_method,.mode=0500},
};
static const kobject_bus_desc dm_desc={
	.properties=dm_properties,.nproperties=ARRAY_SIZE(dm_properties),
	.methods=dm_methods,.nmethods=ARRAY_SIZE(dm_methods),.changed_mode=0400,
};

static void dm_object_workfn(work_struct*work){
	(void)work;
	if(object_bus)(void)kobject_bus_update(object_bus,0);
}

void dm_default_key_object_changed(void){
	if(object_bus&&system_wq)queue_work(system_wq,&dm_object_work);
}

static void dm_object_init(void){
	int r=kobject_bus_register(DM_DEFAULT_KEY_PATH,&dm_desc,NULL,&object_bus);
	if(r)log_warn("cannot publish default-key object: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(dm_object_init);
