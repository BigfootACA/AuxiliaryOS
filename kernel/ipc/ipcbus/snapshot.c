/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-snapshot"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-snapshot.h>
#include<kernel/mm/shmem.h>

int ipcbus_snapshot_reply(ipcbus_kcall*call,const void*value,size_t len,
	uint32_t schema_version,uint64_t instance,uint64_t generation,
	const char*encoding){
	struct file*file=NULL;
	shmem_kmapping*map=NULL;
	ipcbus_writer reply;
	const void*reply_data;
	size_t reply_len;
	void*address;
	int r;
	if(!call||(!value&&len)||len>64U*1024U||!encoding)return -EINVAL;
	if((r=shmem_file_create("ipcbus-snapshot",len,FILE_READ|FILE_WRITE,&file)))
		goto out;
	shmem_allow_sealing(file);
	if((r=shmem_add_seals(file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|
	   SHMEM_SEAL_SEAL))||
	   (r=shmem_kmap(file,0,len,true,&map,&address)))goto out;
	if(len)memcpy(address,value,len);
	shmem_kunmap(map);map=NULL;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"schema_version");
	ipcbus_write_int(&reply,schema_version);
	ipcbus_write_key(&reply,"instance");
	ipcbus_write_int(&reply,MIN(instance,(uint64_t)INT64_MAX));
	ipcbus_write_key(&reply,"generation");
	ipcbus_write_int(&reply,MIN(generation,(uint64_t)INT64_MAX));
	ipcbus_write_key(&reply,"sample_ns");
	ipcbus_write_int(&reply,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&reply,"encoding");ipcbus_write_string(&reply,encoding);
	ipcbus_write_key(&reply,"value");
	ipcbus_write_shm(&reply,0,0,len,false);
	ipcbus_write_map_end(&reply);
	if(!(r=reply.error))r=ipcbus_writer_finish(&reply,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply_files(call,reply_data,reply_len,&file,1);
	ipcbus_writer_fini(&reply);
out:
	if(map)shmem_kunmap(map);
	if(file)file_unref(file);
	return r?-r:0;
}

int ipcbus_snapshot_request(ipcbus_kcall*call,const char**property,
	uint64_t*generation){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	int64_t number;
	if(!call||!property||!generation)return EINVAL;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"property")&&strcmp(key,"generation")))
			return EINVAL;
	}
	if(!(*property=ipcbus_view_string(ipcbus_view_get(request,"property"),
	   NULL)))return EINVAL;
	*generation=0;
	value=ipcbus_view_get(request,"generation");
	if(!value.at)return 0;
	if(!ipcbus_view_int(value,&number)||number<0)return EINVAL;
	*generation=(uint64_t)number;
	return 0;
}
