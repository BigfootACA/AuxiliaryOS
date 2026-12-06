/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <ipcbus.h>
#include <stdio.h>
#include <string.h>
#include "bus.h"

#define F2FS_PATH "/kernel/fs/f2fs"
#define DM_PATH "/kernel/storage/default-key"

static void number(ipcbus_writer *writer,const char *key,uint64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,(int64_t)value);
}

static bool read_number(ipcbus_view args,const char *key,uint64_t *value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(args,key),&number))return false;
	*value=(uint64_t)number;
	return true;
}

static int call(int bus,const char *path,const char *method,ipcbus_writer *writer,
	ipcbus_result *result){
	ipcbus_write_map_end(writer);
	int error=writer->error;
	if(!error&&ipcbus_call_method_writer(bus,path,method,writer,result)<0)error=errno;
	ipcbus_writer_fini(writer);
	if(error)return error;
	if(result->status<0)error=-result->status;
	else if(result->flags&IPCBUS_MSGF_ERROR)error=EIO;
	return error;
}

static void string(ipcbus_writer *writer,const char *key,const char *value){
	ipcbus_write_key(writer,key);
	ipcbus_write_string(writer,value);
}

static int mapping_instance(int bus,struct resize_mapping *mapping){
	char path[IPCBUS_PATH_MAX];
	ipcbus_result result={0};
	uint64_t bytes;
	int n=snprintf(path,sizeof(path),"/kernel/block/%s",mapping->name);
	if(n<0||(size_t)n>=sizeof(path))return ENAMETOOLONG;
	if(ipcbus_read_property(bus,path,"Info",&result)<0)return errno;
	int error=0;
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=EIO;
	else if(!read_number(result.value,"instance",&mapping->instance)||!mapping->instance||
		!read_number(result.value,"size_bytes",&bytes)||bytes%512||bytes/512!=mapping->sectors)
		error=ESTALE;
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_inspect(int bus,const char *backing,struct resize_mapping *mapping){
	ipcbus_writer writer;
	ipcbus_result result={0};
	struct resize_mapping found={0};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	int error=call(bus,DM_PATH,"Inspect",&writer,&result);
	if(error)goto out;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY){error=EBADMSG;goto out;}
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		ipcbus_view view=ipcbus_view_at(result.value,i);
		const char *disk=ipcbus_view_string(ipcbus_view_get(view,"backing"),NULL);
		if(!disk||strcmp(disk,backing))continue;
		if(found.name[0]){error=EBUSY;goto out;}
		const char *name=ipcbus_view_string(ipcbus_view_get(view,"name"),NULL);
		uint64_t start,offset,sector_size;
		if(!name||strncmp(name,"dm-",3)||!name[3]||name[3+strspn(name+3,"0123456789")]||
			strlen(name)>=sizeof(found.name)||
			!read_number(view,"start",&start)||!read_number(view,"offset",&offset)||
			!read_number(view,"backing_start",&found.start_sector)||
			!read_number(view,"length",&found.sectors)||!found.sectors||
			!read_number(view,"iv_offset",&found.iv_offset)||found.iv_offset>INT64_MAX||
			!read_number(view,"dun_start",&found.dun_start)||found.dun_start>INT64_MAX||
			!read_number(view,"sector_size",&sector_size)||sector_size>UINT32_MAX||
			!ipcbus_view_bool(ipcbus_view_get(view,"detached"),&found.detached)||
			(found.detached&&(!read_number(view,"handle",&found.handle)||!found.handle))){
			error=EBADMSG;
			goto out;
		}
		if(start||offset){error=ENOTSUP;goto out;}
		strcpy(found.name,name);
		found.sector_size=(uint32_t)sector_size;
	}
	if(!found.name[0])error=ENOKEY;
	else if(!found.detached)error=mapping_instance(bus,&found);
	if(!error)*mapping=found;
out:
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_detach(int bus,const struct resize_mapping *mapping){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	uint64_t lease;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	string(&writer,"name",mapping->name);
	int error=call(bus,DM_PATH,"Detach",&writer,&result);
	if(!error&&(!read_number(result.value,"handle",&lease)||!lease))error=EUCLEAN;
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_rebind(int bus,const struct resize_mapping *mapping,const char *backing,uint64_t sectors){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"handle",mapping->handle);
	string(&writer,"backing",backing);
	number(&writer,"start",0);
	number(&writer,"length",sectors);
	number(&writer,"offset",0);
	number(&writer,"iv_offset",mapping->iv_offset);
	number(&writer,"dun_start",mapping->dun_start);
	int error=call(bus,DM_PATH,"Rebind",&writer,&result);
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_length(int bus,const struct resize_mapping *mapping,uint64_t sectors){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	string(&writer,"name",mapping->name);
	number(&writer,"length",sectors);
	int error=call(bus,DM_PATH,"Resize",&writer,&result);
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_fs_inspect(int bus,uint64_t instance,uint64_t target,struct resize_filesystem *fs){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	struct resize_filesystem found;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"instance",instance);
	if(target)number(&writer,"target_blocks",target);
	int error=call(bus,F2FS_PATH,"Inspect",&writer,&result);
	if(!error){
		ipcbus_view view=result.value;
		size_t size;
		const void *uuid=ipcbus_view_blob(ipcbus_view_get(view,"uuid"),&size);
		if(!uuid||size!=sizeof(found.uuid)||
			!read_number(view,"blocks",&found.blocks)||!found.blocks||
			!read_number(view,"mapped_blocks",&found.mapped_blocks)||
			found.mapped_blocks<found.blocks||
			!read_number(view,"checkpoint",&found.checkpoint)||
			!read_number(view,"section_blocks",&found.section_blocks)||!found.section_blocks)
			error=EBADMSG;
		else{
			memcpy(found.uuid,uuid,sizeof(found.uuid));
			*fs=found;
		}
	}
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_fs_apply(int bus,uint64_t instance,uint64_t target,const struct resize_filesystem *fs,
	bool check_only){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"instance",instance);
	number(&writer,"target_blocks",target);
	number(&writer,"blocks",fs->blocks);
	number(&writer,"mapped_blocks",fs->mapped_blocks);
	number(&writer,"checkpoint",fs->checkpoint);
	ipcbus_write_key(&writer,"uuid");ipcbus_write_blob(&writer,fs->uuid,sizeof(fs->uuid));
	int error=call(bus,F2FS_PATH,check_only?"Check":"Resize",&writer,&result);
	ipcbus_result_release(bus,&result);
	return error;
}
