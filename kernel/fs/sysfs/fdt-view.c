/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "sysfs-fdt"
#include<defines.h>
#include<kernel/fs/sysfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<libfdt.h>
#include<errno.h>
#include<string.h>

static int size(void*context,size_t*length){
	(void)context;
	if(!fdt_virt_address||fdt_check_header(fdt_virt_address))return ENOENT;
	*length=fdt_totalsize(fdt_virt_address);
	return 0;
}

static int read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	size_t available;
	int error=size(context,&available);
	if(error)return error;
	*done=offset<available?MIN(length,available-(size_t)offset):0;
	if(*done)memcpy(buffer,(const uint8_t*)fdt_virt_address+(size_t)offset,*done);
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
