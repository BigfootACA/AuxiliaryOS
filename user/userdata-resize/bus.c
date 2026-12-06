/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <ipcbus.h>
#include <string.h>
#include "bus.h"

#define F2FS_PATH "/kernel/fs/f2fs"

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

int resize_dm_inspect(int bus,const char *path,struct resize_mapping *mapping){
	ipcbus_writer writer;
	ipcbus_result result={0};
	struct resize_mapping found;
	uint64_t sector_size,flags;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	int error=call(bus,path,"Inspect",&writer,&result);
	if(!error){
		ipcbus_view view=result.value;
		if(!read_number(view,"instance",&found.instance)||!found.instance||
			!read_number(view,"backing",&found.backing)||!found.backing||
			!read_number(view,"start_sector",&found.start_sector)||
			!read_number(view,"sectors",&found.sectors)||!found.sectors||
			!read_number(view,"iv_offset",&found.iv_offset)||
			!read_number(view,"dun_start",&found.dun_start)||
			!read_number(view,"sector_size",&sector_size)||sector_size>UINT32_MAX||
			!read_number(view,"flags",&flags)||flags>UINT32_MAX)error=EBADMSG;
		else{
			found.sector_size=(uint32_t)sector_size;
			found.flags=(uint32_t)flags;
			*mapping=found;
		}
	}
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_detach(int bus,const char *path,uint64_t instance,uint64_t *lease){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"instance",instance);
	int error=call(bus,path,"Detach",&writer,&result);
	if(!error&&(!read_number(result.value,"handle",lease)||!*lease))error=EUCLEAN;
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_rebind(int bus,const char *path,uint64_t lease,uint64_t backing,uint64_t sectors){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"handle",lease);
	number(&writer,"backing",backing);
	number(&writer,"sectors",sectors);
	int error=call(bus,path,"Rebind",&writer,&result);
	ipcbus_result_release(bus,&result);
	return error;
}

int resize_dm_length(int bus,const char *path,uint64_t instance,uint64_t sectors){
	ipcbus_writer writer;
	ipcbus_result result={.timeout_ms=-1};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	number(&writer,"instance",instance);
	number(&writer,"sectors",sectors);
	int error=call(bus,path,"Resize",&writer,&result);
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
