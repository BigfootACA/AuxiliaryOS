/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/storage/block-registry.h>

#define FS_RESIZE_PATH "/kernel/fs/resize"

static int resize_number(ipcbus_view value,uint64_t*out,bool required){
	int64_t number;
	if(!value.at||ipcbus_view_is_null(value))return required?EINVAL:ENOENT;
	if(!ipcbus_view_int(value,&number)||number<0)return EINVAL;
	*out=(uint64_t)number;
	return 0;
}

static bool resize_key(const char*key){
	return key&&(!strcmp(key,"instance")||!strcmp(key,"target_blocks")||
		!strcmp(key,"blocks")||!strcmp(key,"mapped_blocks")||
		!strcmp(key,"generation")||!strcmp(key,"granularity")||
		!strcmp(key,"identity"));
}

static int resize_validate_keys(ipcbus_view request){
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t index=0;index<ipcbus_view_count(request);index++)
		if(!resize_key(ipcbus_view_key_at(request,index,NULL)))return EINVAL;
	return 0;
}

static int resize_find_driver(uint64_t instance,gendisk**disk_out,fs_driver**driver_out){
	fs_driver**drivers=NULL;
	gendisk*disk=NULL;
	size_t written=0,total=0;
	int r;
	if(!instance||!disk_out||!driver_out)return EINVAL;
	*disk_out=NULL,*driver_out=NULL;
	if((r=fs_driver_snapshot(NULL,0,&written,&total))!=0)return r;
	if(total>SIZE_MAX/sizeof(*drivers))return EOVERFLOW;
	if(total&&!(drivers=malloc(total*sizeof(*drivers))))return ENOMEM;
	if((r=fs_driver_snapshot(drivers,total,&written,&total))!=0)goto out;
	if(!(disk=blk_disk_get_by_id(instance))){r=ENODEV;goto out;}
	for(size_t index=0;index<written;index++){
		bool match=false;
		fs_driver*driver=drivers[index];
		if(!driver||!driver->fs_resize_probe||!driver->fs_resize_apply||
			!driver->fs_probe)continue;
		if(driver->fs_probe(disk,&match)==0&&match){
			*disk_out=disk,*driver_out=driver;
			disk=NULL,r=0;
			goto out;
		}
	}
	r=ENOTSUP;
out:
	if(disk)blk_disk_put(disk);
	free(drivers);
	return r;
}

static int resize_expected(ipcbus_view request,fs_resize_info*out){
	size_t size;
	const void*identity;
	if(!out)return EINVAL;
	memzero(out,sizeof(*out));
	if(resize_number(ipcbus_view_get(request,"blocks"),&out->blocks,true)||
		resize_number(ipcbus_view_get(request,"mapped_blocks"),&out->mapped_blocks,true)||
		resize_number(ipcbus_view_get(request,"generation"),&out->generation,true)||
		resize_number(ipcbus_view_get(request,"granularity"),&out->granularity,true))
		return EINVAL;
	identity=ipcbus_view_blob(ipcbus_view_get(request,"identity"),&size);
	if(!identity||size!=sizeof(out->identity))return EBADMSG;
	memcpy(out->identity,identity,sizeof(out->identity));
	return 0;
}

static int resize_reply(ipcbus_kcall*call,const fs_resize_info*info){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"blocks");ipcbus_write_int(&writer,(int64_t)info->blocks);
	ipcbus_write_key(&writer,"mapped_blocks");ipcbus_write_int(&writer,(int64_t)info->mapped_blocks);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,(int64_t)info->generation);
	ipcbus_write_key(&writer,"granularity");ipcbus_write_int(&writer,(int64_t)info->granularity);
	ipcbus_write_key(&writer,"identity");ipcbus_write_blob(&writer,info->identity,sizeof(info->identity));
	ipcbus_write_map_end(&writer);
	r=writer.error?writer.error:ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return r?-r:0;
}

static int resize_inspect(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	gendisk*disk=NULL;
	fs_driver*driver=NULL;
	fs_resize_info info;
	uint64_t instance,target=0;
	int r;
	(void)priv;
	if((r=resize_validate_keys(request))!=0)return -r;
	if((r=resize_number(ipcbus_view_get(request,"instance"),&instance,true))!=0)
		return -r;
	if(ipcbus_view_get(request,"target_blocks").at&&
		(r=resize_number(ipcbus_view_get(request,"target_blocks"),&target,true))!=0)
		return -r;
	if((r=resize_find_driver(instance,&disk,&driver))!=0)return -r;
	r=driver->fs_resize_probe(disk,target,&info);
	blk_disk_put(disk);
	if(r)return -r;
	return resize_reply(call,&info);
}

static int resize_apply(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	gendisk*disk=NULL;
	fs_driver*driver=NULL;
	fs_resize_info expected;
	uint64_t instance,target;
	bool check_only=(bool)(uintptr_t)priv;
	int r;
	if((r=resize_validate_keys(request))!=0)return -r;
	if((r=resize_number(ipcbus_view_get(request,"instance"),&instance,true))!=0||
		(r=resize_number(ipcbus_view_get(request,"target_blocks"),&target,true))!=0)
		return -r;
	if((r=resize_expected(request,&expected))!=0)return -r;
	if((r=resize_find_driver(instance,&disk,&driver))!=0)return -r;
	r=driver->fs_resize_apply(disk,target,&expected,check_only);
	blk_disk_put(disk);
	return r?-r:0;
}

static void fs_resize_init(void){
	ipcbus_kmethod*inspect=NULL,*check=NULL,*resize=NULL;
	int r=ipcbus_kmethod_create_group(FS_RESIZE_PATH,"Inspect",0,0,0600,
		resize_inspect,NULL,&inspect);
	if(!r)r=ipcbus_kmethod_create_group(FS_RESIZE_PATH,"Check",0,0,0600,
		resize_apply,(void*)(uintptr_t)1,&check);
	if(!r)r=ipcbus_kmethod_create_group(FS_RESIZE_PATH,"Resize",0,0,0600,
		resize_apply,NULL,&resize);
	if(r){
		ipcbus_kmethod_destroy(resize);
		ipcbus_kmethod_destroy(check);
		ipcbus_kmethod_destroy(inspect);
		log_error("filesystem resize framework: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(fs_resize_init);
