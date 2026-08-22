/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible /dev/vsock control device.
 */

#define TAG "vsock-device"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<sys/stat.h>
#include<vm_sockets.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/net/socket.h>
#include<kernel/net/vsock.h>

#define VSOCK_DEVICE_MAJOR 10U
#define VSOCK_DEVICE_MINOR 255U

static int vsock_device_ioctl(
	file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result
){
	socket_buffer output={
		.mm=mm,
		.address=(uintn_t)value,
		.length=sizeof(uint32_t),
	};
	uint32_t cid;
	(void)fo;
	(void)result;
	if(action!=IOCTL_VM_SOCKETS_GET_LOCAL_CID)RET(ENOTTY);
	cid=vsock_transport_local_cid();
	return socket_buffer_write(&output,0,&cid,sizeof(cid));
}

static const file_operations vsock_device_operations={
	.ioctl=vsock_device_ioctl,
};

static void vsock_device_register(void){
	int r=devfs_register(
		"vsock",FILE_CHAR,makedev(VSOCK_DEVICE_MAJOR,VSOCK_DEVICE_MINOR),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH,
		&vsock_device_operations,NULL
	);
	if(r)log_warn("failed to register /dev/vsock: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vsock_device_register);
