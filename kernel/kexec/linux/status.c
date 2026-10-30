/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "kexec-status"
#include<defines.h>
#include<kernel/core/kexec-linux.h>
#include<kernel/fs/sysfs.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<string.h>

static int status_size(void*context,size_t*length){
	(void)context;
	*length=2;
	return 0;
}

static int status_read(void*context,uint64_t offset,void*buffer,size_t length,size_t*done){
	bool normal=context&&*(const bool*)context;
	bool loaded=normal?kexec_linux_loaded():kexec_linux_crash_loaded();
	char status[]={loaded?'1':'0','\n'};
	*done=offset<sizeof(status)?MIN(length,sizeof(status)-(size_t)offset):0;
	if(*done)memcpy(buffer,status+(size_t)offset,*done);
	return 0;
}

static const bool normal_image=true;

static const sysfs_attribute normal_status={
	.path="/kernel/kexec_loaded",
	.mode=0444,
	.context=(void*)&normal_image,
	.read=status_read,
	.get_size=status_size,
};

static const sysfs_attribute crash_status={
	.path="/kernel/kexec_crash_loaded",
	.mode=0444,
	.read=status_read,
	.get_size=status_size,
};

static void kexec_status_initialize(void){
	int error=sysfs_register_attribute(&normal_status);
	if(!error)error=sysfs_register_attribute(&crash_status);
	if(error)log_warn("cannot publish kexec status: %s",strerror(error));
}
KERNEL_CONSTRUCTOR(kexec_status_initialize);
