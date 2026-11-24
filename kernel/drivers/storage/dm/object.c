#define TAG "dm-default-key-object"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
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
	r=dm_default_key_rebind(&lease->binding,&device,start,length,offset,&params,lease->binding.key,&mapped);
	if(r){ipcbus_kcall_reply_discard(call);if(device)blk_disk_put(device);}
	else ipcbus_kcall_reply_commit(call);
out:
	mutex_unlock(&lease_lock);
	if(!r)dm_default_key_object_changed();
	return r?-r:0;
}

static int dm_close_method(ipcbus_kcall*call,void*data){
	static const char*const fields[]={"handle"};
	ipcbus_view request;
	dm_default_key_lease*lease;
	ipcbus_writer writer;
	const void*value;
	size_t size;
	uint64_t handle;
	int r=dm_root(call,&request);
	(void)data;
	if(r)return -r;
	if(!dm_fields(request,fields,ARRAY_SIZE(fields)))return -EINVAL;
	if(!dm_number(request,"handle",&handle))return -EINVAL;
	mutex_lock_uninterruptible(&lease_lock);
	if(!(lease=dm_find_lease(handle))){r=ESTALE;goto out;}
	if((r=dm_default_key_binding_close(&lease->binding))!=0){r=ESTALE;goto out;}
	memset(lease,0,sizeof(*lease));
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"closed");ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&value,&size);
	if(!r)r=ipcbus_kcall_reply(call,value,size);
	ipcbus_writer_fini(&writer);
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

static int dm_hex_digit(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int dm_decode_key(const char*text,size_t length,uint8_t bytes[64]){
	if(!text||length!=BLK_CRYPTO_MAX_RAW_KEY_SIZE*2U)return EINVAL;
	for(size_t index=0;index<BLK_CRYPTO_MAX_RAW_KEY_SIZE;index++){
		int high=dm_hex_digit(text[index*2]),low=dm_hex_digit(text[index*2+1]);
		if(high<0||low<0)return EINVAL;
		bytes[index]=(uint8_t)(high<<4|low);
	}
	return 0;
}

static gendisk*dm_create_backing(const char*name){
	static const char prefix[]="/dev/block/by-name/";
	gendisk*disk;
	if(!name||!*name)return NULL;
	disk=blk_disk_get_by_name(name);
	if(!disk&&!strncmp(name,prefix,sizeof(prefix)-1))
		disk=blk_disk_get_by_partlabel(name+sizeof(prefix)-1);
	return disk;
}

static int dm_create_reply(ipcbus_kcall*call,gendisk*disk){
	ipcbus_writer writer;
	const void*reply;
	size_t length;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,disk->name);
	ipcbus_write_key(&writer,"length");ipcbus_write_int(&writer,(int64_t)disk->capacity);
	ipcbus_write_key(&writer,"read_only");ipcbus_write_bool(&writer,disk->read_only);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&reply,&length);
	if(!r)r=ipcbus_kcall_reply_stage(call,reply,length,NULL,0);
	ipcbus_writer_fini(&writer);
	return r;
}

static int dm_create_method(ipcbus_kcall*call,void*data){
	static const char*const fields[]={
		"cipher","key","iv_offset","backing","start","sector_size",
		"iv_large_sectors","allow_discards",
	};
	ipcbus_view request;
	const char*cipher,*key_text,*backing;
	uint64_t iv_offset,start,sector_size;
	size_t key_length;
	bool iv_large_sectors,allow_discards;
	blk_crypto_key*key=NULL;
	dm_default_key_params params;
	dm_target target={0};
	gendisk*device=NULL,*mapped=NULL;
	uint8_t key_bytes[BLK_CRYPTO_MAX_RAW_KEY_SIZE];
	char map_name[FILE_NAME_MAX];
	sector_t available,ratio;
	int r;
	(void)data;
	if((r=dm_root(call,&request))!=0)return -r;
	if(!dm_fields(request,fields,ARRAY_SIZE(fields)))return -EINVAL;
	cipher=ipcbus_view_string(ipcbus_view_get(request,"cipher"),NULL);
	key_text=ipcbus_view_string(ipcbus_view_get(request,"key"),&key_length);
	backing=ipcbus_view_string(ipcbus_view_get(request,"backing"),NULL);
	if(!cipher||strcmp(cipher,"aes-xts-plain64"))return -ENOTSUP;
	if(!dm_number(request,"iv_offset",&iv_offset)||
		!dm_number(request,"start",&start)||!dm_number(request,"sector_size",&sector_size))
		return -EINVAL;
	if(!ipcbus_view_bool(ipcbus_view_get(request,"iv_large_sectors"),&iv_large_sectors)||
		!iv_large_sectors||!ipcbus_view_bool(ipcbus_view_get(request,"allow_discards"),
		&allow_discards))return -EINVAL;
	if(sector_size>UINT32_MAX)return -ERANGE;
	if(!(key=malloc(sizeof(*key))))return -ENOMEM;
	if((r=dm_decode_key(key_text,key_length,key_bytes))!=0)goto out;
	if((r=blk_crypto_init_key(key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,(unsigned)sector_size))!=0)goto out;
	params=(dm_default_key_params){
		.iv_offset=iv_offset,.sector_size=(uint32_t)sector_size,
		.iv_large_sectors=iv_large_sectors,.allow_discards=allow_discards,
	};
	if(!(device=dm_create_backing(backing))){r=ENODEV;goto out;}
	if(start>device->capacity){r=ERANGE;goto out;}
	available=device->capacity-start;
	ratio=sector_size/BLOCK_SECTOR_SIZE;
	if(!ratio){r=EINVAL;goto out;}
	available-=available%ratio;
	if(!available){r=ERANGE;goto out;}
	if((r=dm_target_default_key(&target,0,available,device,start,&params,key))!=0)goto out;
	target.owned_crypto_key=key;
	key=NULL;
	snprintf(map_name,sizeof(map_name),"default-key-%"FMT_U64"-%"FMT_U64,
		device->registry_id,start);
	if((r=dm_create(map_name,NULL,&target,1,blk_disk_read_only(device),&mapped))!=0){
		dm_target_destroy(&target);
		device=NULL;
		goto out;
	}
	device=NULL;
	if((r=dm_create_reply(call,mapped))!=0){
		(void)dm_remove(mapped);
		mapped=NULL;
		goto out;
	}
	ipcbus_kcall_reply_commit(call);
	r=0;
out:
	if(device)blk_disk_put(device);
	if(key){crypto_memzero(key,sizeof(*key));free(key);}
	crypto_memzero(key_bytes,sizeof(key_bytes));
	if(r)ipcbus_kcall_reply_discard(call);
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
	{.name="Inspect",.call=dm_inspect_method,.mode=0500,.group=0},
	{.name="Create",.call=dm_create_method,.mode=0500,.group=0,.flags=IPCBUS_REG_SECRET},
	{.name="Detach",.call=dm_detach_method,.mode=0500,.group=0},
	{.name="Rebind",.call=dm_rebind_method,.mode=0500,.group=0},
	{.name="Close",.call=dm_close_method,.mode=0500,.group=0},
	{.name="Resize",.call=dm_resize_method,.mode=0500,.group=0},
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
