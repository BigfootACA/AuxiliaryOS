/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "smbios"
#include"table-private.h"
#include<stdio.h>
#include<libfdt.h>
#include<kernel/firmware/smbios-dt.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/shmem.h>
#include<kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include<kernel/mm/memory.h>

/* The builder works on a buffer of a megabyte, which needs no run of pages. */
void*smbios_dt_alloc(size_t size){return kvmalloc(size);}
void smbios_dt_free(void*buffer){kvfree(buffer);}

static mutex source_lock=mutex_initiator("smbios");
static bool started;
static firmware_table*original;
static char source[CMDLINE_VALUE_MAX]="baseline";
static kobject_bus*smbios_bus;

static int read_description_file(file*fo,void**data,size_t*size){
	int r;
	r=file_get_size(fo,size);
	if(!r&&*size<sizeof(struct fdt_header))r=EINVAL;
	if(!r&&*size>SMBIOS_DT_LIMIT)r=EFBIG;
	if(!r)r=file_read_all(fo,data,size);
	if(!r&&fdt_check_full(*data,*size))r=EINVAL;
	if(r){free(*data);*data=NULL;}
	return r;
}

static int read_description(const char*path,void**data,size_t*size){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_READ|(file_path_is_url(path)?FILE_URL:0));
	if(r)return r;
	r=read_description_file(fo,data,size);
	file_close(fo);
	return r;
}

static int build_description(const void*dt,size_t size,firmware_table**out){
	uint8_t*baseline=NULL;
	size_t length=0;
	smbios_dt_result result={0};
	smbios3_entry entry={0};
	char error[256]={0},board[CMDLINE_VALUE_MAX];
	const char*name=firmware_board_name(board,sizeof(board));
	int r=smbios_generate_records(fdt_address,&baseline,&length);
	if(!r)r=smbios_dt_build(dt,size,fdt_address,name,baseline,length,&result,error,sizeof(error));
	free(baseline);
	if(r){
		log_error("description rejected: %s (%s)",error,strerror(r));
		return r;
	}
	memcpy(entry.anchor,"_SM3_",5);
	entry.length=sizeof(entry),entry.major=result.version[0],entry.minor=result.version[1];
	entry.document=result.version[2],entry.revision=1,entry.maximum_size=result.size;
	entry.checksum=0-firmware_checksum(&entry,sizeof(entry));
	*out=firmware_table_capture_smbios(&entry,sizeof(entry),result.data,result.size);
	free(result.data);
	return *out?0:EINVAL;
}

static int embedded_description(firmware_table**out){
	struct machine_description*desc=machine_description_get();
	size_t size;
	const void*dt=machine_description_blob(desc,&size);
	int r=0;
	if(!dt||fdt_subnode_offset(dt,0,"smbios")<0)*out=firmware_table_ref(original);
	else if(!(r=build_description(dt,size,out)))
		snprintf(source,sizeof(source),"embedded%s%s",
			machine_description_by_board()?" board":"",
			fdt_getprop(dt,0,"fallback",NULL)?" fallback":"");
	machine_description_put(desc);
	return r;
}

int smbios_description_start(void){
	int r=0;
	mutex_lock_uninterruptible(&source_lock);
	if(started)goto done;
	original=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	if(original)snprintf(source,sizeof(source),"baseline");
	char path[CMDLINE_VALUE_MAX];
	firmware_table*table=NULL;
	void*dt=NULL;
	size_t size=0;
	const char*value=cmdline_get_value(path,sizeof(path),"smbios_dtb");
	if(value&&*value){
		r=read_description(value,&dt,&size);
		if(!r)r=build_description(dt,size,&table);
		free(dt);
		if(r)log_error("cannot load smbios_dtb=%s: %s",value,strerror(r));
		else snprintf(source,sizeof(source),"%s",value);
	}
	if(!table){
		r=embedded_description(&table);
		if(r){log_error("embedded description failed: %s",strerror(r));r=0;}
	}
	if(table){r=firmware_table_replace(table);firmware_table_unref(table);}
	if(!r){started=true;log_info("source: %s",source);}
done:
	mutex_unlock(&source_lock);
	return r;
}

static int description_load(file*fo,const char*label){
	int r=firmware_tables_init();
	void*dt=NULL;
	size_t size=0;
	firmware_table*table=NULL;
	if(r)return r;
	if((r=read_description_file(fo,&dt,&size)))return r;
	mutex_lock_uninterruptible(&source_lock);
	r=build_description(dt,size,&table);
	if(!r)r=firmware_table_replace(table);
	if(!r){snprintf(source,sizeof(source),"%s",label);log_info("source: %s",source);}
	firmware_table_unref(table);
	mutex_unlock(&source_lock);
	free(dt);
	return r;
}

int smbios_description_load(const char*path){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_READ|(file_path_is_url(path)?FILE_URL:0));
	if(r)return r;
	r=description_load(fo,path);
	file_close(fo);
	return r;
}

int smbios_description_clear(void){
	int r=firmware_tables_init();
	firmware_table*table=NULL;
	if(r)return r;
	mutex_lock_uninterruptible(&source_lock);
	r=embedded_description(&table);
	if(!r&&table)r=firmware_table_replace(table);
	if(!r&&!table)r=firmware_table_remove(FIRMWARE_TABLE_SMBIOS3);
	if(!r){
		if(table==original)snprintf(source,sizeof(source),"baseline");
		log_info("source: %s",source);
	}
	firmware_table_unref(table);
	mutex_unlock(&source_lock);
	return r;
}

enum{
	SMBIOS_PROP_INFO,SMBIOS_PROP_TABLE,SMBIOS_PROP_CAPABILITIES,
};

static void smbios_state(firmware_table**table,char*name,size_t name_size,uint64_t*generation){
	mutex_lock_uninterruptible(&source_lock);
	*table=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	if(name_size)snprintf(name,name_size,"%s",source);
	*generation=firmware_table_generation();
	mutex_unlock(&source_lock);
}

static size_t smbios_record_count(const firmware_table*table){
	size_t used,count;
	if(!table||smbios_validate_records(table->bytes+table->payload,table->payload_size,
	   &used,&count))return 0;
	return count;
}

static int smbios_write_info(ipcbus_writer*w){
	firmware_table*table;
	char name[CMDLINE_VALUE_MAX];
	uint64_t generation;
	smbios_state(&table,name,sizeof(name),&generation);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"source");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"size_bytes");ipcbus_write_int(w,firmware_table_size(table));
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_map_end(w);
	firmware_table_unref(table);
	return 0;
}

static int smbios_write_table(ipcbus_writer*w){
	firmware_table*table;
	char name[CMDLINE_VALUE_MAX];
	uint64_t generation;
	smbios_state(&table,name,sizeof(name),&generation);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,smbios_record_count(table));
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,firmware_table_size(table));
	ipcbus_write_key(w,"encoding");ipcbus_write_string(w,"bytes");
	ipcbus_write_map_end(w);
	firmware_table_unref(table);
	return 0;
}

static void smbios_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={"Info","Table","Capabilities"};
	static const char*const methods[]={"Load","LoadSnapshot","Clear","Show","Snapshot"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAY_SIZE(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int smbios_property_read(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	switch(id){
		case SMBIOS_PROP_INFO:return smbios_write_info(w);
		case SMBIOS_PROP_TABLE:return smbios_write_table(w);
		case SMBIOS_PROP_CAPABILITIES:smbios_write_capabilities(w);return 0;
		default:return EINVAL;
	}
}

/* A method that takes no arguments is called with no request at all. */
static int request_map(ipcbus_kcall*call,ipcbus_view*request){
	*request=ipcbus_kcall_request(call);
	if(!request->at||ipcbus_view_is_null(*request))return 0;
	return ipcbus_view_type(*request)==IPCBUS_TYPE_MAP?0:-EINVAL;
}

static int request_keys(ipcbus_view request,const char*const*names,size_t count){
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		bool found=false;
		for(size_t j=0;key&&j<count;j++)if(!strcmp(key,names[j]))found=true;
		if(!found)return -EINVAL;
	}
	return 0;
}

static int request_generation(ipcbus_view request,uint64_t*generation,bool*have){
	ipcbus_view value=ipcbus_view_get(request,"generation");
	int64_t wanted;
	*have=false;
	if(!value.at||ipcbus_view_is_null(value))return 0;
	if(!ipcbus_view_int(value,&wanted)||wanted<0)return -EINVAL;
	*generation=wanted,*have=true;
	return 0;
}

static int smbios_snapshot_file(const firmware_table*table,size_t*length,file**out){
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*address;
	int r;
	if(!table||!length||!out)return EINVAL;
	*out=NULL;
	size_t size=firmware_table_size(table);
	if((r=shmem_file_create("firmware-smbios",size,FILE_READ|FILE_WRITE,&fo)))return r;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL))||
	   (r=shmem_kmap(fo,0,size,true,&map,&address)))goto out;
	memcpy(address,firmware_table_data(table),size);
	shmem_kunmap(map);
	map=NULL;
	*length=size;
	*out=fo;
	return 0;
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	return r;
}

static void smbios_changed(void){
	if(!smbios_bus)return;
	int r=kobject_bus_update(smbios_bus,SMBIOS_PROP_TABLE);
	if(r)log_warn("cannot publish SMBIOS replacement: %s",strerror(r));
}

static int load_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"path"};
	ipcbus_view request;
	size_t length;
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((r=request_map(call,&request))||(r=request_keys(request,keys,ARRAY_SIZE(keys))))return r;
	const char*path=ipcbus_view_string(ipcbus_view_get(request,"path"),&length);
	if(!path||!length||length>=CMDLINE_VALUE_MAX||memchr(path,0,length))return -EINVAL;
	r=smbios_description_load(path);
	if(!r)smbios_changed();
	return -r;
}

static int load_snapshot_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"file"};
	ipcbus_view request;
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((r=request_map(call,&request))||(r=request_keys(request,keys,ARRAY_SIZE(keys))))return r;
	file*fo=ipcbus_kcall_file(call,ipcbus_view_get(request,"file"));
	if(!fo)return -EINVAL;
	r=description_load(fo,"file descriptor");
	file_unref(fo);
	if(!r)smbios_changed();
	return -r;
}

static int clear_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request;
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((r=request_map(call,&request))||(r=request_keys(request,NULL,0)))return r;
	r=smbios_description_clear();
	if(!r)smbios_changed();
	return -r;
}

static int show_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	(void)priv;
	if((r=request_map(call,&request))||(r=request_keys(request,NULL,0)))return r;
	r=firmware_tables_init();
	if(r)return -r;
	mutex_lock_uninterruptible(&source_lock);
	firmware_table*table=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"source"),ipcbus_write_string(&w,source);
	ipcbus_write_key(&w,"size"),ipcbus_write_int(&w,firmware_table_size(table));
	if(table)ipcbus_write_key(&w,"table"),
		ipcbus_write_blob(&w,table->bytes+table->payload,table->payload_size);
	ipcbus_write_map_end(&w);
	mutex_unlock(&source_lock);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	firmware_table_unref(table);
	return -r;
}

static int snapshot_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"property","generation"};
	ipcbus_view request;
	uint64_t wanted,generation;
	bool have;
	file*fo=NULL;
	size_t length=0;
	int r;
	(void)priv;
	if((r=request_map(call,&request))||(r=request_keys(request,keys,ARRAY_SIZE(keys)))||
	   (r=request_generation(request,&wanted,&have)))return r;
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property)return -EINVAL;
	if(strcmp(property,"Table"))return -EOPNOTSUPP;
	firmware_table*table;
	char name[CMDLINE_VALUE_MAX];
	smbios_state(&table,name,sizeof(name),&generation);
	if(!table)r=ENOENT;
	else if(have&&wanted!=generation)r=EAGAIN;
	else r=smbios_snapshot_file(table,&length,&fo);
	ipcbus_writer w;
	const void*data;
	size_t reply_len;
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"schema_version");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
		ipcbus_write_key(&w,"source");ipcbus_write_string(&w,name);
		ipcbus_write_key(&w,"length_bytes");ipcbus_write_int(&w,length);
		ipcbus_write_key(&w,"encoding");ipcbus_write_string(&w,"bytes");
		ipcbus_write_key(&w,"value");ipcbus_write_shm(&w,0,0,length,false);
		ipcbus_write_map_end(&w);
		if(!(r=ipcbus_writer_finish(&w,&data,&reply_len)))
			r=ipcbus_kcall_reply_files(call,data,reply_len,&fo,1);
		ipcbus_writer_fini(&w);
	}
	if(fo)file_unref(fo);
	firmware_table_unref(table);
	return -r;
}

static const kobject_bus_property smbios_properties[]={
	{.name="Info",.type=IPCBUS_TYPE_MAP,.id=SMBIOS_PROP_INFO,.mode=0444,.lazy=true,.get=smbios_property_read},
	{.name="Table",.type=IPCBUS_TYPE_MAP,.id=SMBIOS_PROP_TABLE,.mode=IPCBUS_ADMIN_ONLY|0444,.lazy=true,.get=smbios_property_read},
	{.name="Capabilities",.type=IPCBUS_TYPE_MAP,.id=SMBIOS_PROP_CAPABILITIES,.mode=0444,.lazy=true,.get=smbios_property_read},
};
static const kobject_bus_method smbios_methods[]={
	{.name="Load",.call=load_call,.mode=0700,.group=0},
	{.name="LoadSnapshot",.call=load_snapshot_call,.mode=0700,.group=0},
	{.name="Clear",.call=clear_call,.mode=0700,.group=0},
	{.name="Show",.call=show_call,.mode=IPCBUS_ADMIN_ONLY|0555,.group=0},
	{.name="Snapshot",.call=snapshot_call,.mode=IPCBUS_ADMIN_ONLY|0500,.group=0},
};
static const kobject_bus_desc smbios_desc={
	.properties=smbios_properties,.nproperties=ARRAY_SIZE(smbios_properties),
	.methods=smbios_methods,.nmethods=ARRAY_SIZE(smbios_methods),
};

static void smbios_bus_init(void){
	static const char path[]="/kernel/firmware/smbios";
	kobject_bus*bus=NULL;
	ipcbus_kmethod*raw=NULL;
	int r=kobject_bus_register(path,&smbios_desc,NULL,&bus);
	if(!r)r=ipcbus_kmethod_create_service(path,"ReadForSummary","deviced",show_call,NULL,&raw);
	if(r){
		if(bus)kobject_bus_unregister(bus);
		log_error("register SMBIOS object: %s",strerror(r));
	}else smbios_bus=bus;
}

REGISTER_TASK_INIT(smbios_bus_init);
