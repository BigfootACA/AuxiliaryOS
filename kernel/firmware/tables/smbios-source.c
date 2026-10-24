/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "smbios"
#include"table-private.h"
#include<stdio.h>
#include<libfdt.h>
#include<kernel/firmware/smbios-dt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/sync.h>

extern const uint8_t smbios_embedded_data[];
extern const uint64_t smbios_embedded_size;

static mutex source_lock=mutex_initiator("smbios");
static bool started;
static firmware_table*original;
static char source[CMDLINE_VALUE_MAX]="baseline";

static int read_description(const char*path,void**data,size_t*size){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_READ);
	if(r)return r;
	r=file_get_size(fo,size);
	if(!r&&*size<sizeof(struct fdt_header))r=EINVAL;
	if(!r&&*size>SMBIOS_DT_LIMIT)r=EFBIG;
	if(!r)r=file_read_all(fo,data,size);
	file_close(fo);
	if(!r&&fdt_check_full(*data,*size))r=EINVAL;
	if(r){free(*data);*data=NULL;}
	return r;
}

static int build_description(const void*dt,size_t size,firmware_table**out){
	uint8_t*baseline=NULL;
	size_t length=0;
	smbios_dt_result result={0};
	smbios3_entry entry={0};
	char error[256]={0};
	int r=smbios_generate_records(fdt_address,&baseline,&length);
	if(!r)r=smbios_dt_build(dt,size,fdt_address,baseline,length,&result,error,sizeof(error));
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
	const void*dt=smbios_dt_select(smbios_embedded_data,smbios_embedded_size,fdt_address);
	if(!dt){*out=firmware_table_ref(original);return 0;}
	int r=build_description(dt,fdt_totalsize(dt),out);
	if(!r)snprintf(source,sizeof(source),"embedded%s",fdt_getprop(dt,0,"fallback",NULL)?" fallback":"");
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

int smbios_description_load(const char*path){
	int r=firmware_tables_init();
	void*dt=NULL;
	size_t size=0;
	firmware_table*table=NULL;
	if(r)return r;
	if((r=read_description(path,&dt,&size)))return r;
	mutex_lock_uninterruptible(&source_lock);
	r=build_description(dt,size,&table);
	if(!r)r=firmware_table_replace(table);
	if(!r){snprintf(source,sizeof(source),"%s",path);log_info("source: external %s",source);}
	firmware_table_unref(table);
	mutex_unlock(&source_lock);
	free(dt);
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

static int load_call(ipcbus_kcall*call,void*priv){
	size_t length;
	const char*path=ipcbus_view_string(ipcbus_view_get(ipcbus_kcall_request(call),"path"),&length);
	(void)priv;
	if(!path||!length||length>=CMDLINE_VALUE_MAX||memchr(path,0,length))return -EINVAL;
	return -smbios_description_load(path);
}

static int clear_call(ipcbus_kcall*call,void*priv){
	(void)call,(void)priv;
	return -smbios_description_clear();
}

static int show_call(ipcbus_kcall*call,void*priv){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r=firmware_tables_init();
	(void)priv;
	if(r)return -r;
	mutex_lock_uninterruptible(&source_lock);
	firmware_table*table=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"source"),ipcbus_write_string(&w,source);
	ipcbus_write_key(&w,"size"),ipcbus_write_int(&w,firmware_table_size(table));
	if(table){
		ipcbus_write_key(&w,"table"),ipcbus_write_blob(&w,table->bytes+table->payload,table->payload_size);
	}
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&length)))r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	firmware_table_unref(table);
	mutex_unlock(&source_lock);
	return -r;
}

static void smbios_bus_init(void){
	static const struct{const char*name;ipcbus_kmethod_fn fn;bool write;}methods[]={
		{"Load",load_call,true},{"Clear",clear_call,true},{"Show",show_call,false},
	};
	for(size_t i=0;i<ARRAY_SIZE(methods);i++){
		ipcbus_kmethod*m;
		int r=ipcbus_kmethod_create("/kernel/firmware/smbios",methods[i].name,methods[i].fn,NULL,&m);
		if(!r&&methods[i].write){
			r=ipcbus_kmethod_set_perm(m,0,0,0700,NULL,0);
			if(r)ipcbus_kmethod_destroy(m);
		}
		if(r)log_error("register %s: %s",methods[i].name,strerror(r));
	}
}

REGISTER_TASK_INIT(smbios_bus_init);
