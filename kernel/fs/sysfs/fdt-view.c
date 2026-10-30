/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "sysfs-fdt"
#include<defines.h>
#include<kernel/fs/sysfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/firmware/table.h>
#include<libfdt.h>
#include<errno.h>
#include<string.h>

static int retained(firmware_table**table,size_t*length){
	int r=firmware_tables_init();
	firmware_table*current=firmware_table_get(FIRMWARE_TABLE_FDT);
	if(!current)return r?:ENOENT;
	if(!firmware_table_data(current)){
		firmware_table_unref(current);
		return EINVAL;
	}
	*table=current;
	*length=firmware_table_size(current);
	return 0;
}

static int size(void*context,size_t*length){
	firmware_table*table=NULL;
	(void)context;
	int r=retained(&table,length);
	firmware_table_unref(table);
	return r;
}

static int read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	firmware_table*table=NULL;
	size_t available;
	(void)context;
	int error=retained(&table,&available);
	if(error)return error;
	*done=offset<available?MIN(length,available-(size_t)offset):0;
	if(*done)memcpy(buffer,(const uint8_t*)firmware_table_data(table)+(size_t)offset,*done);
	firmware_table_unref(table);
	return 0;
}

static const sysfs_attribute attribute={
	.path="/firmware/fdt",
	.mode=0400,
	.read=read,
	.get_size=size,
};

static void sysfs_fdt_initialize(void){
	if(!fdt_virt_address||fdt_check_header(fdt_virt_address))return;
	int error=sysfs_register_attribute(&attribute);
	if(error)log_warn("cannot publish firmware FDT: %s",strerror(error));
}
KERNEL_CONSTRUCTOR(sysfs_fdt_initialize);
