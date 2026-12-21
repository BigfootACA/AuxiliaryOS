/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "vdisk-objects"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/storage/vdisk.h>
#include<kernel/task/sync.h>
#include"vdisk-private.h"

typedef struct vdisk_leaf{
	unsigned slot;
	char name[FILE_NAME_MAX];
	char path[256];
	uint64_t generation;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*format_prop;
	ipcbus_kproperty*backing_prop;
	ipcbus_kproperty*chain_prop;
	ipcbus_kproperty*capacity_prop;
	ipcbus_kproperty*logical_block_prop;
	ipcbus_kproperty*read_only_prop;
	ipcbus_kproperty*partscan_prop;
	ipcbus_kproperty*state_prop;
	ipcbus_kproperty*snapshots_prop;
	ipcbus_kproperty*capabilities_prop;
	ipcbus_kmethod*detach;
	ipcbus_kmethod*flush;
	ipcbus_kmethod*inspect;
	ipcbus_kchannel*changed;
}vdisk_leaf;

static vdisk_leaf vdisk_leaves[VDISK_LIMIT];
static mutex vdisk_objects_lock=mutex_initiator("vdisk-objects");
static ipcbus_collection vdisk_root;
static ipcbus_kmethod*vdisk_root_create;
static ipcbus_kmethod*vdisk_root_detach;
static ipcbus_kmethod*vdisk_root_flush;
static ipcbus_kmethod*vdisk_root_inspect;
static ipcbus_kproperty*vdisk_root_capabilities;
static bool vdisk_objects_ready;

static const char*const vdisk_leaf_properties[]={
	"Instance","Device","Generation","Format","Backing","Chain","Capacity",
	"LogicalBlockSize","ReadOnly","Partscan","State","Snapshots","Capabilities",
};
static const char*const vdisk_leaf_methods[]={"Detach","Flush","Inspect"};
static const char*const vdisk_leaf_channels[]={"Changed"};
static const char*const vdisk_root_properties[]={"Count","Generation"};
static const char*const vdisk_root_methods[]={
	"Create","Detach","Flush","Inspect","ListPage",
};
static const char*const vdisk_root_channels[]={"Changed"};

static void vdisk_leaf_destroy(vdisk_leaf*leaf);

static void vdisk_send_name(ipcbus_kchannel*ch,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!ch||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,name)&&!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(ch,data,len);
	ipcbus_writer_fini(&w);
}

static int vdisk_write_capabilities(ipcbus_writer*w,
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

static int vdisk_check_keys(ipcbus_view view,const char*const*keys,size_t nkeys){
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

static int vdisk_arg_int(ipcbus_view view,const char*name,int64_t min,
	int64_t max,int64_t*out,bool*has){
	ipcbus_view value=ipcbus_view_get(view,name);
	int64_t number;
	if(!value.at){if(has)*has=false;return 0;}
	if(!ipcbus_view_int(value,&number)||number<min||number>max)return EINVAL;
	*out=number;
	if(has)*has=true;
	return 0;
}

static int vdisk_arg_bool(ipcbus_view view,const char*name,bool*out,bool*has){
	ipcbus_view value=ipcbus_view_get(view,name);
	if(!value.at){if(has)*has=false;return 0;}
	if(!ipcbus_view_bool(value,out))return EINVAL;
	if(has)*has=true;
	return 0;
}

static int vdisk_slot_request(ipcbus_kcall*call,uint32_t*instance,
	uint64_t*generation,bool*has_instance,bool*has_generation){
	static const char*const keys[]={"instance","generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t number;
	int r;
	*instance=0;*generation=0;
	*has_instance=false;*has_generation=false;
	if(!request.at||ipcbus_view_is_null(request))return 0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return r;
	if((r=vdisk_arg_int(request,"instance",1,UINT32_MAX,&number,has_instance)))
		return r;
	if(*has_instance)*instance=(uint32_t)number;
	if((r=vdisk_arg_int(request,"generation",1,INT64_MAX,&number,
	   has_generation)))return r;
	if(*has_generation)*generation=(uint64_t)number;
	return 0;
}

static vdisk_leaf*vdisk_leaf_value(unsigned slot){
	return slot<VDISK_LIMIT?vdisk_leaves+slot:NULL;
}

static int vdisk_leaf_info(void*priv,struct vdisk_device_info*info){
	vdisk_leaf*leaf=priv;
	return vdisk_device_info_get(leaf->slot,info);
}

static int vdisk_leaf_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_int(w,info.instance);
}

static int vdisk_leaf_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_int(w,(int64_t)info.generation);
}

static int vdisk_leaf_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_string(w,info.name);
}

static int vdisk_leaf_format_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_string(w,info.format);
}

static int vdisk_leaf_capacity_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_int(w,(int64_t)info.capacity);
}

static int vdisk_leaf_logical_block_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_int(w,info.logical_block_size);
}

static int vdisk_leaf_read_only_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_bool(w,info.read_only);
}

static int vdisk_leaf_partscan_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	return ipcbus_write_bool(w,info.partscan);
}

static int vdisk_leaf_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct vdisk_device_info info;
	int r;
	(void)read;
	if((r=vdisk_leaf_info(priv,&info)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ready");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"dirty");ipcbus_write_bool(w,info.dirty);
	ipcbus_write_key(w,"read_only");ipcbus_write_bool(w,info.read_only);
	ipcbus_write_key(w,"media_present");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,(int64_t)info.generation);
	ipcbus_write_map_end(w);
	return w->error;
}

static int vdisk_leaf_backing_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	vdisk_leaf*leaf=priv;
	(void)read;
	return vdisk_device_backing_write(leaf->slot,0,0,false,false,w);
}

static int vdisk_leaf_chain_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	vdisk_leaf*leaf=priv;
	(void)read;
	return vdisk_device_chain_write(leaf->slot,0,0,false,false,w);
}

static int vdisk_leaf_snapshots_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	vdisk_leaf*leaf=priv;
	(void)read;
	return vdisk_device_snapshots_write(leaf->slot,0,0,false,false,w);
}

static int vdisk_leaf_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return vdisk_write_capabilities(w,vdisk_leaf_properties,
		ARRAY_SIZE(vdisk_leaf_properties),vdisk_leaf_methods,
		ARRAY_SIZE(vdisk_leaf_methods),vdisk_leaf_channels,
		ARRAY_SIZE(vdisk_leaf_channels));
}

static int vdisk_leaf_detach_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","generation"};
	vdisk_leaf*leaf=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance,generation;
	bool has_instance,has_generation;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=vdisk_arg_int(request,"instance",1,UINT32_MAX,&instance,
	   &has_instance)))return -r;
	if(!has_instance)return -EINVAL;
	if((r=vdisk_arg_int(request,"generation",1,INT64_MAX,&generation,
	   &has_generation)))return -r;
	if(!has_generation)return -EINVAL;
	r=vdisk_device_detach_slot(leaf->slot,(uint32_t)instance,
		(uint64_t)generation,true,true);
	return r?-r:0;
}

static int vdisk_leaf_flush_call(ipcbus_kcall*call,void*priv){
	vdisk_leaf*leaf=priv;
	uint32_t instance;
	uint64_t generation;
	bool has_instance,has_generation;
	int r=vdisk_slot_request(call,&instance,&generation,&has_instance,
		&has_generation);
	if(r)return -r;
	r=vdisk_device_flush_slot(leaf->slot,instance,generation,
		has_instance,has_generation);
	return r?-r:0;
}

static int vdisk_leaf_inspect_call(ipcbus_kcall*call,void*priv){
	vdisk_leaf*leaf=priv;
	uint32_t instance;
	uint64_t generation;
	bool has_instance,has_generation;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=vdisk_slot_request(call,&instance,&generation,&has_instance,
		&has_generation);
	if(r)return -r;
	ipcbus_writer_init(&w,NULL,0);
	r=vdisk_device_inspect_write(leaf->slot,instance,generation,
		has_instance,has_generation,&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int vdisk_leaf_init(vdisk_leaf*leaf,unsigned slot){
	int r;
	memzero(leaf,sizeof(*leaf));
	leaf->slot=slot;
	snprintf(leaf->name,sizeof(leaf->name),"vdisk%02u",slot);
	snprintf(leaf->path,sizeof(leaf->path),"%s/%s",VDISK_OBJECT_PATH,
		leaf->name);
#define VDISK_OBJECT_CREATE(_what,_call) do{ \
	if((r=(_call)))goto fail; \
}while(0)
	VDISK_OBJECT_CREATE("Instance",ipcbus_kproperty_create_lazy(leaf->path,
		"Instance",0,0444,NULL,vdisk_leaf_instance_read,leaf,
		&leaf->instance_prop));
	VDISK_OBJECT_CREATE("Device",ipcbus_kproperty_create_lazy(leaf->path,
		"Device",0,0444,NULL,vdisk_leaf_device_read,leaf,
		&leaf->device_prop));
	VDISK_OBJECT_CREATE("Generation",ipcbus_kproperty_create_lazy(leaf->path,
		"Generation",0,0444,NULL,vdisk_leaf_generation_read,leaf,
		&leaf->generation_prop));
	VDISK_OBJECT_CREATE("Format",ipcbus_kproperty_create_lazy(leaf->path,
		"Format",0,0444,NULL,vdisk_leaf_format_read,leaf,
		&leaf->format_prop));
	VDISK_OBJECT_CREATE("Backing",ipcbus_kproperty_create_lazy(leaf->path,
		"Backing",0,0400,NULL,vdisk_leaf_backing_read,leaf,
		&leaf->backing_prop));
	VDISK_OBJECT_CREATE("Chain",ipcbus_kproperty_create_lazy(leaf->path,
		"Chain",0,0400,NULL,vdisk_leaf_chain_read,leaf,
		&leaf->chain_prop));
	VDISK_OBJECT_CREATE("Capacity",ipcbus_kproperty_create_lazy(leaf->path,
		"Capacity",0,0444,NULL,vdisk_leaf_capacity_read,leaf,
		&leaf->capacity_prop));
	VDISK_OBJECT_CREATE("LogicalBlockSize",ipcbus_kproperty_create_lazy(
		leaf->path,"LogicalBlockSize",0,0444,NULL,
		vdisk_leaf_logical_block_read,leaf,&leaf->logical_block_prop));
	VDISK_OBJECT_CREATE("ReadOnly",ipcbus_kproperty_create_lazy(leaf->path,
		"ReadOnly",0,0444,NULL,vdisk_leaf_read_only_read,leaf,
		&leaf->read_only_prop));
	VDISK_OBJECT_CREATE("Partscan",ipcbus_kproperty_create_lazy(leaf->path,
		"Partscan",0,0444,NULL,vdisk_leaf_partscan_read,leaf,
		&leaf->partscan_prop));
	VDISK_OBJECT_CREATE("State",ipcbus_kproperty_create_lazy(leaf->path,
		"State",0,0444,NULL,vdisk_leaf_state_read,leaf,&leaf->state_prop));
	VDISK_OBJECT_CREATE("Snapshots",ipcbus_kproperty_create_lazy(leaf->path,
		"Snapshots",0,0444,NULL,vdisk_leaf_snapshots_read,leaf,
		&leaf->snapshots_prop));
	VDISK_OBJECT_CREATE("Capabilities",ipcbus_kproperty_create_lazy(
		leaf->path,"Capabilities",0,0444,NULL,
		vdisk_leaf_capabilities_read,leaf,&leaf->capabilities_prop));
	VDISK_OBJECT_CREATE("Detach",ipcbus_kmethod_create_group(leaf->path,
		"Detach",0,0,0600,vdisk_leaf_detach_call,leaf,&leaf->detach));
	VDISK_OBJECT_CREATE("Flush",ipcbus_kmethod_create_group(leaf->path,
		"Flush",0,0,0600,vdisk_leaf_flush_call,leaf,&leaf->flush));
	VDISK_OBJECT_CREATE("Inspect",ipcbus_kmethod_create_group(leaf->path,
		"Inspect",0,0,0600,vdisk_leaf_inspect_call,leaf,&leaf->inspect));
	VDISK_OBJECT_CREATE("Changed",ipcbus_kchannel_create_mode(leaf->path,
		"Changed",0444,&leaf->changed));
	return 0;
fail:
	vdisk_leaf_destroy(leaf);
	return r;
#undef VDISK_OBJECT_CREATE
}

static void vdisk_leaf_destroy(vdisk_leaf*leaf){
	if(leaf->changed)ipcbus_kchannel_destroy(leaf->changed);
	if(leaf->inspect)ipcbus_kmethod_destroy(leaf->inspect);
	if(leaf->flush)ipcbus_kmethod_destroy(leaf->flush);
	if(leaf->detach)ipcbus_kmethod_destroy(leaf->detach);
	if(leaf->capabilities_prop)ipcbus_kproperty_destroy(leaf->capabilities_prop);
	if(leaf->snapshots_prop)ipcbus_kproperty_destroy(leaf->snapshots_prop);
	if(leaf->state_prop)ipcbus_kproperty_destroy(leaf->state_prop);
	if(leaf->partscan_prop)ipcbus_kproperty_destroy(leaf->partscan_prop);
	if(leaf->read_only_prop)ipcbus_kproperty_destroy(leaf->read_only_prop);
	if(leaf->logical_block_prop)
		ipcbus_kproperty_destroy(leaf->logical_block_prop);
	if(leaf->capacity_prop)ipcbus_kproperty_destroy(leaf->capacity_prop);
	if(leaf->chain_prop)ipcbus_kproperty_destroy(leaf->chain_prop);
	if(leaf->backing_prop)ipcbus_kproperty_destroy(leaf->backing_prop);
	if(leaf->format_prop)ipcbus_kproperty_destroy(leaf->format_prop);
	if(leaf->generation_prop)ipcbus_kproperty_destroy(leaf->generation_prop);
	if(leaf->device_prop)ipcbus_kproperty_destroy(leaf->device_prop);
	if(leaf->instance_prop)ipcbus_kproperty_destroy(leaf->instance_prop);
}

static int vdisk_root_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return vdisk_write_capabilities(w,vdisk_root_properties,
		ARRAY_SIZE(vdisk_root_properties),vdisk_root_methods,
		ARRAY_SIZE(vdisk_root_methods),vdisk_root_channels,
		ARRAY_SIZE(vdisk_root_channels));
}

static int vdisk_create_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"backing","format","read_only","partscan",
		"recover_log","cache_bytes"};
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	file*backing=NULL;
	struct vdisk_device_result result;
	const char*format_str=NULL;
	char format[VDISK_FORMAT_MAX];
	bool read_only=true,partscan=false,recover_log=false,present;
	int64_t cache_bytes=0;
	ipcbus_writer w;
	const void*data;
	size_t len;
	char path[256];
	int r;
	(void)priv;
	memzero(&result,sizeof(result));
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!(value=ipcbus_view_get(request,"backing")).at)return -EINVAL;
	if(!(backing=ipcbus_kcall_file(call,value)))return -EINVAL;
	if((value=ipcbus_view_get(request,"format")).at){
		if(!ipcbus_view_is_null(value)){
			if(!(format_str=ipcbus_view_string(value,NULL))||
			   !*format_str||strlen(format_str)>=sizeof(format)){
				r=EINVAL;goto out;
			}
			strlcpy(format,format_str,sizeof(format));
		}
	}
	if((r=vdisk_arg_bool(request,"read_only",&read_only,&present)))goto out;
	if(!present)read_only=true;
	if((r=vdisk_arg_bool(request,"partscan",&partscan,&present)))goto out;
	if(!present)partscan=false;
	if((r=vdisk_arg_bool(request,"recover_log",&recover_log,&present)))goto out;
	if(!present)recover_log=false;
	if((r=vdisk_arg_int(request,"cache_bytes",0,VDISK_MAX_CACHE_BYTES,
	   &cache_bytes,&present)))goto out;
	if(recover_log){r=ENOTSUP;goto out;}
	r=vdisk_device_create(backing,format_str?format:"auto",read_only,
		partscan,(uint64_t)cache_bytes,&result);
	if(r)goto out;
	snprintf(path,sizeof(path),"%s/%s",VDISK_OBJECT_PATH,result.name);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"device");ipcbus_write_string(&w,result.name);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,result.instance);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,result.generation);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,result.format);
	ipcbus_write_key(&w,"capacity");ipcbus_write_int(&w,(int64_t)result.capacity);
	ipcbus_write_key(&w,"logical_block_size");
	ipcbus_write_int(&w,result.logical_block_size);
	ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,result.read_only);
	ipcbus_write_key(&w,"chain_depth");ipcbus_write_int(&w,result.chain_depth);
	ipcbus_write_key(&w,"partscan");ipcbus_write_bool(&w,result.partscan);
	ipcbus_write_key(&w,"cache_bytes");
	ipcbus_write_int(&w,(int64_t)result.cache_bytes);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
out:
	if(backing)file_unref(backing);
	return r?-r:0;
}

static int vdisk_root_detach_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance,generation;
	bool has_instance,has_generation;
	unsigned slot;
	int r;
	(void)priv;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=vdisk_arg_int(request,"instance",1,UINT32_MAX,&instance,
	   &has_instance)))return -r;
	if(!has_instance)return -EINVAL;
	if((r=vdisk_arg_int(request,"generation",1,INT64_MAX,&generation,
	   &has_generation)))return -r;
	if(!has_generation)return -EINVAL;
	if((r=vdisk_device_find_instance((uint32_t)instance,&slot)))
		return -r;
	r=vdisk_device_detach_slot(slot,(uint32_t)instance,(uint64_t)generation,
		true,true);
	return r?-r:0;
}

static int vdisk_root_flush_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance,generation=0;
	bool has_instance,has_generation;
	unsigned slot;
	int r;
	(void)priv;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=vdisk_arg_int(request,"instance",1,UINT32_MAX,&instance,
	   &has_instance)))return -r;
	if(!has_instance)return -EINVAL;
	if((r=vdisk_arg_int(request,"generation",1,INT64_MAX,&generation,
	   &has_generation)))return -r;
	if((r=vdisk_device_find_instance((uint32_t)instance,&slot)))return -r;
	r=vdisk_device_flush_slot(slot,(uint32_t)instance,(uint64_t)generation,
		true,has_generation);
	return r?-r:0;
}

static int vdisk_root_inspect_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance,generation=0;
	bool has_instance,has_generation;
	unsigned slot;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	(void)priv;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=vdisk_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=vdisk_arg_int(request,"instance",1,UINT32_MAX,&instance,
	   &has_instance)))return -r;
	if(!has_instance)return -EINVAL;
	if((r=vdisk_arg_int(request,"generation",1,INT64_MAX,&generation,
	   &has_generation)))return -r;
	if((r=vdisk_device_find_instance((uint32_t)instance,&slot)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	r=vdisk_device_inspect_write(slot,(uint32_t)instance,
		(uint64_t)generation,true,has_generation,&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int vdisk_objects_init(void){
	unsigned done=0;
	int r=0;
	mutex_lock_uninterruptible(&vdisk_objects_lock);
	if(vdisk_objects_ready)goto out;
	for(done=0;done<VDISK_LIMIT;done++)
		if((r=vdisk_leaf_init(vdisk_leaves+done,done)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(VDISK_OBJECT_PATH,"Capabilities",0,
	   0444,NULL,vdisk_root_capabilities_read,NULL,
	   &vdisk_root_capabilities)))goto fail;
	if((r=ipcbus_kmethod_create_group(VDISK_OBJECT_PATH,"Create",0,0,0600,
	   vdisk_create_call,NULL,&vdisk_root_create)))goto fail;
	if((r=ipcbus_kmethod_create_group(VDISK_OBJECT_PATH,"Detach",0,0,0600,
	   vdisk_root_detach_call,NULL,&vdisk_root_detach)))goto fail;
	if((r=ipcbus_kmethod_create_group(VDISK_OBJECT_PATH,"Flush",0,0,0600,
	   vdisk_root_flush_call,NULL,&vdisk_root_flush)))goto fail;
	if((r=ipcbus_kmethod_create_group(VDISK_OBJECT_PATH,"Inspect",0,0,0600,
	   vdisk_root_inspect_call,NULL,&vdisk_root_inspect)))goto fail;
	if((r=ipcbus_collection_init(&vdisk_root,VDISK_OBJECT_PATH)))goto fail;
	vdisk_objects_ready=true;
out:
	mutex_unlock(&vdisk_objects_lock);
	return r;
fail:
	if(vdisk_root_inspect){
		ipcbus_kmethod_destroy(vdisk_root_inspect);
		vdisk_root_inspect=NULL;
	}
	if(vdisk_root_flush){
		ipcbus_kmethod_destroy(vdisk_root_flush);
		vdisk_root_flush=NULL;
	}
	if(vdisk_root_detach){
		ipcbus_kmethod_destroy(vdisk_root_detach);
		vdisk_root_detach=NULL;
	}
	if(vdisk_root_create){
		ipcbus_kmethod_destroy(vdisk_root_create);
		vdisk_root_create=NULL;
	}
	if(vdisk_root_capabilities){
		ipcbus_kproperty_destroy(vdisk_root_capabilities);
		vdisk_root_capabilities=NULL;
	}
	ipcbus_collection_destroy(&vdisk_root);
	while(done)vdisk_leaf_destroy(vdisk_leaves+--done);
	mutex_unlock(&vdisk_objects_lock);
	return r;
}

static int vdisk_objects_prepare(void){
	return vdisk_objects_init();
}
REGISTER_IPCBUS_NAMESPACE(vdisk_objects,VDISK_OBJECT_PATH,vdisk_objects_prepare);

void vdisk_object_configured(unsigned slot){
	struct vdisk_device_info info;
	vdisk_leaf*leaf;
	if(vdisk_objects_init())return;
	if(!(leaf=vdisk_leaf_value(slot)))return;
	if(vdisk_device_info_get(slot,&info))return;
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	(void)ipcbus_collection_add(&vdisk_root,leaf->path,info.instance);
	vdisk_send_name(leaf->changed,"Device");
	vdisk_send_name(leaf->changed,"Format");
	vdisk_send_name(leaf->changed,"State");
	vdisk_send_name(leaf->changed,"Generation");
}

void vdisk_object_unconfigured(unsigned slot){
	vdisk_leaf*leaf;
	if(!vdisk_objects_ready)return;
	if(!(leaf=vdisk_leaf_value(slot)))return;
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	ipcbus_collection_remove(&vdisk_root,leaf->path);
	vdisk_send_name(leaf->changed,"Device");
	vdisk_send_name(leaf->changed,"Format");
	vdisk_send_name(leaf->changed,"State");
	vdisk_send_name(leaf->changed,"Generation");
}

void vdisk_object_changed(unsigned slot,const char*property){
	vdisk_leaf*leaf;
	if(!vdisk_objects_ready)return;
	if(!(leaf=vdisk_leaf_value(slot)))return;
	__atomic_add_fetch(&leaf->generation,1,__ATOMIC_ACQ_REL);
	vdisk_send_name(leaf->changed,property);
	vdisk_send_name(leaf->changed,"Generation");
}
