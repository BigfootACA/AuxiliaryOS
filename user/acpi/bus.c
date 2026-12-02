/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Tables the kernel generated itself, when no firmware handed it any:
 * listed by /kernel/firmware/acpi Snapshot and read with ReadTable.
 */

#include"acpi-table.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>

#define ACPI_BUS_PATH "/kernel/firmware/acpi"
#define ACPI_BUS_TIMEOUT_MS 5000

static int bus_open(void){
	int bus=ipcbus_create();
	if(bus<0)return -1;
	ipcbus_set_timeout(bus,ACPI_BUS_TIMEOUT_MS);
	return bus;
}

bool acpi_bus_path(const char*path){
	return path&&!strncmp(path,ACPI_TABLE_BUS_PREFIX,strlen(ACPI_TABLE_BUS_PREFIX));
}

/* The SHM window ReadTable answers with, copied out. */
static int copy_table(int bus,const char*signature,int64_t instance,void**data,size_t*size){
	ipcbus_writer w;
	ipcbus_result result={0};
	ipcbus_shm_ref shm;
	void*at=NULL;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"signature");ipcbus_write_string(&w,signature);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,ACPI_BUS_PATH,"ReadTable",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0)return -1;
	if(result.status<0||!ipcbus_view_shm(ipcbus_view_get(result.value,"value"),&shm)||
	   !shm.size||shm.size>ACPI_TABLE_FILE_MAX){
		r=result.status<0?-result.status:EPROTO;
		ipcbus_result_release(bus,&result);
		errno=r;
		return -1;
	}
	if(ipcbus_shm_map(&shm,false,&at)<0){
		r=errno;
		ipcbus_result_release(bus,&result);
		errno=r;
		return -1;
	}
	if((*data=malloc((size_t)shm.size)))memcpy(*data,at,(size_t)shm.size),*size=(size_t)shm.size;
	(void)ipcbus_shm_unmap(&shm,at);
	ipcbus_result_release(bus,&result);
	if(!*data){errno=ENOMEM;return -1;}
	return 0;
}

int acpi_bus_read(const char*path,void**data,size_t*size){
	char signature[ACPI_TABLE_SIGNATURE_MAX+1U],*end;
	const char*at;
	long long instance;
	int bus,r,saved;
	*data=NULL,*size=0;
	if(!acpi_bus_path(path)){
		errno=EINVAL;
		return -1;
	}
	at=path+strlen(ACPI_TABLE_BUS_PREFIX);
	if(strlen(at)<=ACPI_TABLE_SIGNATURE_MAX||at[ACPI_TABLE_SIGNATURE_MAX]!='/'){
		errno=EINVAL;
		return -1;
	}
	memcpy(signature,at,ACPI_TABLE_SIGNATURE_MAX);
	signature[ACPI_TABLE_SIGNATURE_MAX]=0;
	errno=0;
	instance=strtoll(at+ACPI_TABLE_SIGNATURE_MAX+1U,&end,10);
	if(errno||*end||instance<1){
		errno=EINVAL;
		return -1;
	}
	if((bus=bus_open())<0)return -1;
	r=copy_table(bus,signature,instance,data,size);
	saved=errno;
	ipcbus_destroy(bus);
	errno=saved;
	return r;
}

int acpi_bus_scan(
	acpi_table_entry*entries,size_t capacity,size_t*count,size_t*rejected
){
	ipcbus_writer w;
	ipcbus_result result={0};
	size_t found=0,bad=0;
	int bus,r;
	if((bus=bus_open())<0)return -1;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"property");ipcbus_write_string(&w,"Tables");
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,ACPI_BUS_PATH,"Snapshot",&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0){
		r=errno;
		ipcbus_destroy(bus);
		errno=r;
		return -1;
	}
	if(result.status<0){
		r=-result.status;
		ipcbus_result_release(bus,&result);
		ipcbus_destroy(bus);
		errno=r;
		return -1;
	}
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		ipcbus_view row=ipcbus_view_at(result.value,i);
		const char*signature=ipcbus_view_string(ipcbus_view_get(row,"signature"),NULL);
		char path[ACPI_TABLE_PATH_MAX];
		acpi_table_entry parsed;
		void*data=NULL;
		size_t size=0;
		int64_t instance;
		if(!signature||strlen(signature)!=ACPI_TABLE_SIGNATURE_MAX||
		   !ipcbus_view_int(ipcbus_view_get(row,"instance"),&instance)||instance<1){
			bad++;
			continue;
		}
		snprintf(path,sizeof(path),ACPI_TABLE_BUS_PREFIX "%s/%lld",signature,(long long)instance);
		if(copy_table(bus,signature,instance,&data,&size)<0||
		   !acpi_table_parse(data,size,path,&parsed)){
			free(data),bad++;
			continue;
		}
		free(data);
		if(found<capacity)entries[found]=parsed;
		found++;
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(found>capacity){
		bad+=found-capacity;
		found=capacity;
	}
	*count=found;
	if(rejected)*rejected=bad;
	return 0;
}
