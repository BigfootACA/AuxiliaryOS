/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "loop-objects"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/storage/block.h>
#include<kernel/task/sync.h>
#include"block-inventory-private.h"
#include"loop-private.h"

struct loop_leaf{
	char name[FILE_NAME_MAX];
	char path[256];
	uint32_t instance;
	uint64_t generation;
	bool configured,ever_configured;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*backing;
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*device;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*configure;
	ipcbus_kmethod*detach;
	ipcbus_kmethod*resize;
	ipcbus_kmethod*set_flags;
	ipcbus_kchannel*changed;
};

static struct loop_leaf loop_leaves[LOOP_LIMIT];
static mutex loop_objects_lock=mutex_initiator("loop-objects");
static ipcbus_collection loop_root;
static ipcbus_kmethod*loop_create;
static ipcbus_kproperty*loop_root_capabilities;
static bool loop_objects_ready;
static uint32_t loop_leaf_serial;

static const char*const loop_leaf_properties[]={
	"Instance","Device","Generation","Backing","Info","State","Capabilities",
};
static const char*const loop_leaf_methods[]={
	"Configure","Detach","Resize","SetFlags",
};
static const char*const loop_leaf_channels[]={"Changed"};

static void loop_send_name(ipcbus_kchannel*ch,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!ch||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,name)&&!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(ch,data,len);
	ipcbus_writer_fini(&w);
}

static struct loop_leaf*loop_leaf_find(const char*name){
	if(!name)return NULL;
	for(unsigned i=0;i<LOOP_LIMIT;i++)
		if(!strcmp(loop_leaves[i].name,name))return loop_leaves+i;
	return NULL;
}

static int loop_arg_int(ipcbus_view view,const char*name,int64_t min,
	int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

static int loop_check_keys(ipcbus_view view,const char*const*keys,
	size_t nkeys){
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*key=ipcbus_view_key_at(view,i,NULL);
		bool found=false;
		if(!key)return EINVAL;
		for(size_t k=0;k<nkeys;k++)if(!strcmp(key,keys[k])){
			found=true;
			break;
		}
		if(!found)return EINVAL;
	}
	return 0;
}

static int loop_arg_bool(ipcbus_view view,const char*name,bool*out,
	bool*present){
	ipcbus_view value=ipcbus_view_get(view,name);
	if(!value.at){
		if(present)*present=false;
		return 0;
	}
	if(!ipcbus_view_bool(value,out))return EINVAL;
	if(present)*present=true;
	return 0;
}

static int loop_write_capabilities(ipcbus_writer*w,
	const char*const*properties,size_t nproperties,
	const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	return w->error;
}

static int loop_leaf_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	(void)read;
	return ipcbus_write_int(w,leaf->instance);
}

static int loop_leaf_backing_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	struct loop_backing_info info;
	int r;
	(void)read;
	if((r=loop_backing_info(leaf->name,&info)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"configured");ipcbus_write_bool(w,info.configured);
	ipcbus_write_key(w,"offset_bytes");ipcbus_write_int(w,info.offset_bytes);
	ipcbus_write_key(w,"size_limit_bytes");
	ipcbus_write_int(w,info.size_limit_bytes);
	ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,info.read_only);
	ipcbus_write_key(w,"autoclear");ipcbus_write_bool(w,info.autoclear);
	ipcbus_write_key(w,"partscan");ipcbus_write_bool(w,info.partscan);
	ipcbus_write_key(w,"direct_io");ipcbus_write_bool(w,info.direct_io);
	ipcbus_write_key(w,"private_copy");ipcbus_write_bool(w,info.private_copy);
	ipcbus_write_key(w,"logical_block_bytes");
	ipcbus_write_int(w,info.logical_block_bytes);
	ipcbus_write_map_end(w);
	return w->error;
}

static int loop_leaf_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	(void)read;
	if(!__atomic_load_n(&leaf->configured,__ATOMIC_ACQUIRE))return ENODEV;
	return block_object_info(w,leaf->name);
}

static int loop_leaf_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	(void)read;
	if(!__atomic_load_n(&leaf->configured,__ATOMIC_ACQUIRE))return ENODEV;
	return block_object_state(w,leaf->name);
}

static int loop_leaf_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	char path[256];
	(void)read;
	if(!__atomic_load_n(&leaf->configured,__ATOMIC_ACQUIRE))
		return ipcbus_write_null(w);
	if(kobject_bus_path(path,sizeof(path),"/kernel/block",leaf->name))
		return ENAMETOOLONG;
	return ipcbus_write_string(w,path);
}

static int loop_leaf_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return loop_write_capabilities(w,loop_leaf_properties,
		ARRAY_SIZE(loop_leaf_properties),loop_leaf_methods,
		ARRAY_SIZE(loop_leaf_methods),loop_leaf_channels,
		ARRAY_SIZE(loop_leaf_channels));
}

static int loop_leaf_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct loop_leaf*leaf=priv;
	(void)read;
	return ipcbus_write_int(w,__atomic_load_n(&leaf->generation,
		__ATOMIC_ACQUIRE));
}

static bool loop_leaf_instance_ok(struct loop_leaf*leaf,int64_t instance){
	return (uint32_t)instance==__atomic_load_n(&leaf->instance,
		__ATOMIC_ACQUIRE);
}

static int loop_parse_config(ipcbus_kcall*call,const char*leaf_name,
	bool configure,struct loop_device_config*config,struct file**backing_out){
	static const char*const create_keys[]={"backing","offset_bytes",
		"size_limit_bytes","read_only","autoclear","partscan","direct_io",
		"private_copy","logical_block_bytes"};
	static const char*const configure_keys[]={"instance","backing",
		"offset_bytes","size_limit_bytes","read_only","autoclear","partscan",
		"direct_io","private_copy","logical_block_bytes"};
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	struct loop_leaf*leaf=leaf_name?loop_leaf_find(leaf_name):NULL;
	int64_t number;
	bool present;
	bool private_present=false;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	if((r=loop_check_keys(request,configure?configure_keys:create_keys,
	   configure?ARRAY_SIZE(configure_keys):ARRAY_SIZE(create_keys))))
		return r;
	if(configure){
		if(!leaf)return ENODEV;
		if((r=loop_arg_int(request,"instance",1,INT32_MAX,&number)))
			return r;
		if(!loop_leaf_instance_ok(leaf,number))return ESTALE;
	}
	if(!(value=ipcbus_view_get(request,"backing")).at)return EINVAL;
	if(!config->backing){
		config->backing=ipcbus_kcall_file(call,value);
		if(!config->backing)return EINVAL;
		*backing_out=config->backing;
	}
	if((r=loop_arg_bool(request,"read_only",&config->read_only,&present)))
		return r;
	if(!present)config->read_only=true;
	if((r=loop_arg_bool(request,"autoclear",&config->autoclear,&present)))
		return r;
	if(!present)config->autoclear=true;
	if((r=loop_arg_bool(request,"partscan",&config->partscan,&present)))
		return r;
	if(!present)config->partscan=true;
	if((r=loop_arg_bool(request,"direct_io",&config->direct_io,&present)))
		return r;
	if(!present)config->direct_io=false;
	if((r=loop_arg_bool(request,"private_copy",&config->private_copy,
		&private_present)))return r;
	if(!private_present)config->private_copy=false;
	if(ipcbus_view_get(request,"offset_bytes").at){
		if((r=loop_arg_int(request,"offset_bytes",0,INT64_MAX,&number)))
			return r;
		config->offset_bytes=(uint64_t)number;
	}
	if(ipcbus_view_get(request,"size_limit_bytes").at){
		if((r=loop_arg_int(request,"size_limit_bytes",0,INT64_MAX,
		   &number)))return r;
		config->size_limit_bytes=(uint64_t)number;
	}
	if(ipcbus_view_get(request,"logical_block_bytes").at){
		if((r=loop_arg_int(request,"logical_block_bytes",0,4096,
		   &number)))return r;
		config->logical_block_bytes=(unsigned)number;
	}
	if(config->private_copy){
		for(size_t i=0;i<ipcbus_view_count(request);i++){
			const char*key=ipcbus_view_key_at(request,i,NULL);
			bool allowed=key&&(!strcmp(key,"backing")||
				!strcmp(key,"private_copy")||
				(configure&&!strcmp(key,"instance")));
			if(!allowed)return EINVAL;
		}
		config->read_only=false;
		config->autoclear=false;
		config->direct_io=false;
		config->offset_bytes=0;
		config->size_limit_bytes=0;
		config->logical_block_bytes=LOOP_MIN_BLOCK;
	}
	return 0;
}

static int loop_configure_reply(ipcbus_kcall*call,const char*name){
	struct loop_leaf*leaf=loop_leaf_find(name);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!leaf)return -ENODEV;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,leaf->path);
	ipcbus_write_key(&w,"instance");
	ipcbus_write_int(&w,__atomic_load_n(&leaf->instance,__ATOMIC_ACQUIRE));
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int loop_create_call(ipcbus_kcall*call,void*priv){
	struct loop_device_config config={0};
	struct file*backing=NULL;
	char name[FILE_NAME_MAX];
	int r;
	(void)priv;
	r=loop_parse_config(call,NULL,false,&config,&backing);
	if(!r)r=loop_configure(&config,name,sizeof(name));
	if(backing)file_unref(backing);
	if(r)return -r;
	return loop_configure_reply(call,name);
}

static int loop_leaf_configure_call(ipcbus_kcall*call,void*priv){
	struct loop_leaf*leaf=priv;
	struct loop_device_config config={0};
	struct file*backing=NULL;
	int r;
	r=loop_parse_config(call,leaf->name,true,&config,&backing);
	if(!r)r=loop_configure_slot((unsigned)(leaf-loop_leaves),&config,NULL,0);
	if(backing)file_unref(backing);
	return r?-r:0;
}

static int loop_leaf_detach_call(ipcbus_kcall*call,void*priv){
	struct loop_leaf*leaf=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	static const char*const keys[]={"instance"};
	int64_t instance;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=loop_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=loop_arg_int(request,"instance",1,INT32_MAX,&instance)))return -r;
	if(!loop_leaf_instance_ok(leaf,instance))return -ESTALE;
	{
		int r=loop_detach(leaf->name);
		return r?-r:0;
	}
}

static int loop_leaf_resize_call(ipcbus_kcall*call,void*priv){
	struct loop_leaf*leaf=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	static const char*const keys[]={"instance","size_limit_bytes"};
	int64_t instance,size;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=loop_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=loop_arg_int(request,"instance",1,INT32_MAX,&instance)))return -r;
	if(!loop_leaf_instance_ok(leaf,instance))return -ESTALE;
	if((r=loop_arg_int(request,"size_limit_bytes",0,INT64_MAX,&size)))
		return -r;
	r=loop_resize(leaf->name,(uint64_t)size);
	return r?-r:0;
}

static int loop_leaf_set_flags_call(ipcbus_kcall*call,void*priv){
	struct loop_leaf*leaf=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	static const char*const keys[]={"instance","autoclear","direct_io"};
	int64_t instance;
	bool autoclear=false,direct_io=false,present;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=loop_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=loop_arg_int(request,"instance",1,INT32_MAX,&instance)))return -r;
	if(!loop_leaf_instance_ok(leaf,instance))return -ESTALE;
	if((r=loop_arg_bool(request,"autoclear",&autoclear,&present)))return -r;
	if(!present)return -EINVAL;
	if((r=loop_arg_bool(request,"direct_io",&direct_io,&present)))return -r;
	if(!present)return -EINVAL;
	r=loop_set_flags(leaf->name,autoclear,direct_io);
	return r?-r:0;
}

#define LOOP_OBJECT_CREATE(_what,_call) do{ \
	if((r=(_call))){ \
		log_error("loop ipcbus: %s: %s",_what,strerror(r)); \
		goto fail; \
	} \
}while(0)

static int loop_leaf_init(struct loop_leaf*leaf,unsigned index){
	int r;
	snprintf(leaf->name,sizeof(leaf->name),"loop%u",index);
	if(kobject_bus_path(leaf->path,sizeof(leaf->path),LOOP_OBJECT_PATH,
	   leaf->name))return ENAMETOOLONG;
	leaf->instance=++loop_leaf_serial;
	leaf->generation=1;
	LOOP_OBJECT_CREATE("Instance",ipcbus_kproperty_create_lazy(leaf->path,
		"Instance",0,0444,NULL,loop_leaf_instance_read,leaf,
		&leaf->instance_prop));
	LOOP_OBJECT_CREATE("Generation",ipcbus_kproperty_create_lazy(leaf->path,
		"Generation",0,0444,NULL,loop_leaf_generation_read,leaf,
		&leaf->generation_prop));
	LOOP_OBJECT_CREATE("Backing",ipcbus_kproperty_create_lazy(leaf->path,
		"Backing",0,0444,NULL,loop_leaf_backing_read,leaf,&leaf->backing));
	LOOP_OBJECT_CREATE("Info",ipcbus_kproperty_create_lazy(leaf->path,
		"Info",0,0444,NULL,loop_leaf_info_read,leaf,&leaf->info));
	LOOP_OBJECT_CREATE("State",ipcbus_kproperty_create_lazy(leaf->path,
		"State",0,0444,NULL,loop_leaf_state_read,leaf,&leaf->state));
	LOOP_OBJECT_CREATE("Device",ipcbus_kproperty_create_lazy(leaf->path,
		"Device",0,0444,NULL,loop_leaf_device_read,leaf,&leaf->device));
	LOOP_OBJECT_CREATE("Capabilities",ipcbus_kproperty_create_lazy(leaf->path,
		"Capabilities",0,0444,NULL,loop_leaf_capabilities_read,leaf,
		&leaf->capabilities));
	LOOP_OBJECT_CREATE("Configure",ipcbus_kmethod_create_group(leaf->path,"Configure",0,0,0700,
		loop_leaf_configure_call,leaf,&leaf->configure));
	LOOP_OBJECT_CREATE("Detach",ipcbus_kmethod_create_group(leaf->path,"Detach",0,0,0700,
		loop_leaf_detach_call,leaf,&leaf->detach));
	LOOP_OBJECT_CREATE("Resize",ipcbus_kmethod_create_group(leaf->path,"Resize",0,0,0700,
		loop_leaf_resize_call,leaf,&leaf->resize));
	LOOP_OBJECT_CREATE("SetFlags",ipcbus_kmethod_create_group(leaf->path,"SetFlags",0,0,0700,
		loop_leaf_set_flags_call,leaf,&leaf->set_flags));
	LOOP_OBJECT_CREATE("Changed",ipcbus_kchannel_create_mode(leaf->path,
		"Changed",0444,&leaf->changed));
	return 0;
fail:
	return r;
}

static int loop_root_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const methods[]={"Create","ListPage"};
	(void)read;(void)priv;
	return loop_write_capabilities(w,NULL,0,methods,ARRAY_SIZE(methods),
		NULL,0);
}

static int loop_objects_init(void){
	unsigned done=0;
	int r=0;
	mutex_lock_uninterruptible(&loop_objects_lock);
	if(loop_objects_ready)goto out;
	for(done=0;done<LOOP_LIMIT;done++)
		if((r=loop_leaf_init(loop_leaves+done,done)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(LOOP_OBJECT_PATH,"Capabilities",0,
	   0444,NULL,loop_root_capabilities_read,NULL,&loop_root_capabilities)))
		goto fail;
	r=ipcbus_kmethod_create_group(LOOP_OBJECT_PATH,"Create",0,0,0700,loop_create_call,NULL,&loop_create);
	if(r)goto fail;
	if((r=ipcbus_collection_init(&loop_root,LOOP_OBJECT_PATH)))goto fail;
	loop_objects_ready=true;
out:
	mutex_unlock(&loop_objects_lock);
	return r;
fail:
	if(loop_create)ipcbus_kmethod_destroy(loop_create),loop_create=NULL;
	if(loop_root_capabilities)ipcbus_kproperty_destroy(loop_root_capabilities),
		loop_root_capabilities=NULL;
	ipcbus_collection_destroy(&loop_root);
	while(done){
		struct loop_leaf*leaf=loop_leaves+--done;
		if(leaf->changed)ipcbus_kchannel_destroy(leaf->changed);
		if(leaf->set_flags)ipcbus_kmethod_destroy(leaf->set_flags);
		if(leaf->resize)ipcbus_kmethod_destroy(leaf->resize);
		if(leaf->detach)ipcbus_kmethod_destroy(leaf->detach);
		if(leaf->configure)ipcbus_kmethod_destroy(leaf->configure);
		if(leaf->capabilities)ipcbus_kproperty_destroy(leaf->capabilities);
		if(leaf->device)ipcbus_kproperty_destroy(leaf->device);
		if(leaf->state)ipcbus_kproperty_destroy(leaf->state);
		if(leaf->info)ipcbus_kproperty_destroy(leaf->info);
		if(leaf->backing)ipcbus_kproperty_destroy(leaf->backing);
		if(leaf->generation_prop)
			ipcbus_kproperty_destroy(leaf->generation_prop);
		if(leaf->instance_prop)ipcbus_kproperty_destroy(leaf->instance_prop);
	}
	mutex_unlock(&loop_objects_lock);
	return r;
}

static int loop_objects_prepare(void){
	int r=loop_objects_init();
	return r;
}
REGISTER_IPCBUS_NAMESPACE(loop_objects,LOOP_OBJECT_PATH,loop_objects_prepare);

void loop_object_configured(const char*name){
	struct loop_leaf*leaf;
	if(loop_objects_init())return;
	if(!(leaf=loop_leaf_find(name)))return;
	if(__atomic_exchange_n(&leaf->ever_configured,true,__ATOMIC_ACQ_REL)){
		uint32_t instance=__atomic_add_fetch(&leaf->instance,1,__ATOMIC_ACQ_REL);
		if(!instance)__atomic_store_n(&leaf->instance,1,__ATOMIC_RELEASE);
	}
	__atomic_store_n(&leaf->configured,true,__ATOMIC_RELEASE);
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	(void)ipcbus_collection_add(&loop_root,leaf->path,leaf->instance);
	loop_send_name(leaf->changed,"Backing");
	loop_send_name(leaf->changed,"Info");
	loop_send_name(leaf->changed,"State");
	loop_send_name(leaf->changed,"Device");
	loop_send_name(leaf->changed,"Generation");
}

void loop_object_unconfigured(const char*name){
	struct loop_leaf*leaf;
	if(!loop_objects_ready)return;
	if(!(leaf=loop_leaf_find(name)))return;
	__atomic_store_n(&leaf->configured,false,__ATOMIC_RELEASE);
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	ipcbus_collection_remove(&loop_root,leaf->path);
	loop_send_name(leaf->changed,"Backing");
	loop_send_name(leaf->changed,"Info");
	loop_send_name(leaf->changed,"State");
	loop_send_name(leaf->changed,"Device");
	loop_send_name(leaf->changed,"Generation");
}

void loop_object_changed(const char*name,const char*property){
	struct loop_leaf*leaf;
	if(!loop_objects_ready)return;
	if(!(leaf=loop_leaf_find(name)))return;
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	loop_send_name(leaf->changed,property);
	loop_send_name(leaf->changed,"Generation");
}
