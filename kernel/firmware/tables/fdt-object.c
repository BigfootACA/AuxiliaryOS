/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "firmware-fdt"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/system-state.h>
#include<kernel/crypt/hash.h>
#include<kernel/firmware/table.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/shmem.h>
#include<kernel/ns/capable.h>
#include"fdt-object-private.h"

#define FDT_PATH "/kernel/firmware/fdt"
#define FDT_INSTANCE 1
#define FDT_GENERATION 1

enum{
	FDT_PROP_INFO,FDT_PROP_BLOB,
};

static int fdt_validate(const firmware_table*table){
	const void*data=firmware_table_data(table);
	size_t size=firmware_table_size(table);
	if(!data||size<sizeof(struct fdt_header)||fdt_check_full(data,size))return EINVAL;
	return 0;
}

static int fdt_hash(const firmware_table*table,uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE]){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash)return errno?:ENOMEM;
	int r=crypto_hash_update(hash,firmware_table_data(table),firmware_table_size(table));
	if(!r)r=crypto_hash_final(hash,digest,CRYPTO_SHA256_DIGEST_SIZE);
	crypto_hash_free(hash);
	return r;
}

static int fdt_get(firmware_table**out){
	int r=firmware_tables_init();
	firmware_table*table=firmware_table_get(FIRMWARE_TABLE_FDT);
	if(!table)return r?:ENOENT;
	if((r=fdt_validate(table))){
		firmware_table_unref(table);
		return r;
	}
	*out=table;
	return 0;
}

int firmware_fdt_snapshot_file(const firmware_table*table,size_t*length,struct file**out){
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*addr;
	int r;
	if(!table||!length||!out)return EINVAL;
	*out=NULL;
	if((r=fdt_validate(table))||
	   (r=shmem_file_create("firmware-fdt",firmware_table_size(table),FILE_READ|FILE_WRITE,&fo)))return r;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL))||
	   (r=shmem_kmap(fo,0,firmware_table_size(table),true,&map,&addr)))goto out;
	memcpy(addr,firmware_table_data(table),firmware_table_size(table));
	shmem_kunmap(map);
	map=NULL;
	*length=firmware_table_size(table);
	*out=fo;
	return 0;
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	return r;
}

static int fdt_write_info(ipcbus_writer*w,const firmware_table*table){
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	int r=fdt_hash(table,digest);
	if(r)return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"size_bytes");ipcbus_write_int(w,firmware_table_size(table));
	ipcbus_write_key(w,"version");ipcbus_write_int(w,fdt_version(firmware_table_data(table)));
	ipcbus_write_key(w,"source");ipcbus_write_string(w,"boot");
	ipcbus_write_key(w,"sha256");ipcbus_write_blob(w,digest,sizeof(digest));
	ipcbus_write_map_end(w);
	return 0;
}

static int fdt_write_blob(ipcbus_writer*w,const firmware_table*table){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,FDT_GENERATION);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,firmware_table_size(table));
	ipcbus_write_key(w,"encoding");ipcbus_write_string(w,"bytes");
	ipcbus_write_map_end(w);
	return 0;
}

static int fdt_property_read(ipcbus_writer*w,void*data,unsigned int id){
	firmware_table*table=NULL;
	(void)data;
	int r=fdt_get(&table);
	if(r)return r;
	if(id==FDT_PROP_INFO)r=fdt_write_info(w,table);
	else r=fdt_write_blob(w,table);
	firmware_table_unref(table);
	return r;
}

static int fdt_snapshot(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t wanted;
	size_t len=0;
	file*shm=NULL;
	firmware_table*table=NULL;
	int r;
	(void)data;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property)return -EINVAL;
	if(strcmp(property,"Blob"))return -EOPNOTSUPP;
	ipcbus_view generation=ipcbus_view_get(request,"generation");
	if(generation.at&&!ipcbus_view_is_null(generation)){
		if(!ipcbus_view_int(generation,&wanted)||wanted<0)return -EINVAL;
		if(wanted!=FDT_GENERATION)return -EAGAIN;
	}
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"property")&&strcmp(key,"generation")))return -EINVAL;
	}
	if((r=fdt_get(&table)))return -r;
	if((r=firmware_fdt_snapshot_file(table,&len,&shm)))goto out;
	ipcbus_writer w;
	const void*reply_data;
	size_t reply_len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"schema_version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,FDT_INSTANCE);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,FDT_GENERATION);
	ipcbus_write_key(&w,"sample_ns");ipcbus_write_int(&w,system_sample_ns());
	ipcbus_write_key(&w,"encoding");ipcbus_write_string(&w,"bytes");
	ipcbus_write_key(&w,"value");ipcbus_write_shm(&w,0,0,len,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply_files(call,reply_data,reply_len,&shm,1);
	ipcbus_writer_fini(&w);
out:
	if(shm)file_unref(shm);
	firmware_table_unref(table);
	return r?-r:0;
}

static const kobject_bus_property fdt_properties[]={
#define PROP(_name,_id) {.name=(_name),.type=IPCBUS_TYPE_MAP,.id=(_id),.mode=0444,.lazy=true,.get=fdt_property_read}
	PROP("Info",FDT_PROP_INFO),PROP("Blob",FDT_PROP_BLOB),
};
static const kobject_bus_method fdt_methods[]={
	{.name="Snapshot",.call=fdt_snapshot,.mode=0500,.group=0},
};
static const kobject_bus_desc fdt_desc={
	.properties=fdt_properties,.nproperties=ARRAY_SIZE(fdt_properties),
	.methods=fdt_methods,.nmethods=ARRAY_SIZE(fdt_methods),
};

static void firmware_fdt_init(void){
	if(!fdt_address||fdt_check_header(fdt_address))return;
	kobject_bus*bus=NULL;
	int r=kobject_bus_register(FDT_PATH,&fdt_desc,NULL,&bus);
	if(r)log_warn("cannot publish firmware FDT object: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(firmware_fdt_init);
