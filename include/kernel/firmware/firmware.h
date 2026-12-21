/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel firmware file loader.
 */

#ifndef _KERNEL_FIRMWARE_H
#define _KERNEL_FIRMWARE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct device device;
typedef struct file file;
typedef struct completion completion;
typedef bool(*firmware_available_fn)(bool storage,void*private);

typedef struct firmware{
	const uint8_t*data;
	size_t size;
	void*allocation;
	file*source;
	/* The path actually opened, which may differ from the requested name. */
	char*name;
}firmware;

/* Relative names are resolved below /lib/firmware and /usr/lib/firmware. */
extern int request_firmware(const firmware**out,const char*name,device*dev);
/*
 * name's base name inside directory, a location the driver knows about such
 * as the firmware directory of a filesystem URL on a firmware partition.
 */
extern int request_firmware_in(const firmware**out,const char*directory,const char*name,device*dev);
/*
 * The read-only URL of directory on a GPT partition, by its detected
 * filesystem ("ext4://[block:partlabel:vendor_a]/firmware").
 */
extern int firmware_partition_url(const char*partition,const char*directory,char*path,size_t size);
/* Detect a GPT partition's filesystem and load through its read-only URL. */
extern int request_firmware_partition(const firmware**out,const char*partition,
	const char*directory,const char*name,device*dev);

/*
 * The image is not there: no such file, or no such device yet. Drivers map
 * this to EPROBE_DEFER when storage may still appear.
 */
header_func bool firmware_missing(int error){
	return error==ENOENT||error==ENOTDIR||error==ENXIO||error==ENODEV;
}
extern int request_firmware_into_buf(
	const firmware**out,const char*name,device*dev,void*buffer,size_t capacity
);
extern int request_firmware_into_buf_relative(
	const firmware*reference,const firmware**out,const char*name,
	device*dev,void*buffer,size_t capacity
);
extern void release_firmware(const firmware*fw);

/* Probes run before the root filesystem exists; tasks started from them wait for it here. */
extern void firmware_root_ready(void);
extern bool firmware_root_available(void);
extern int firmware_root_wait(void);
/* A missing source can be retried after initial storage enumeration settles. */
extern void firmware_storage_ready(void);
extern bool firmware_storage_available(void);
extern int firmware_storage_wait(void);
/* Wait for root or storage readiness while allowing one owner to cancel. */
extern int firmware_wait_cancelable(
	bool storage,completion*cancel,firmware_available_fn available,void*private
);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*firmware_wait_test_hook)(bool storage,void*private);
extern void firmware_test_set_wait_hook(firmware_wait_test_hook hook,void*private);
extern void firmware_test_reset_ready(void);
#endif

#endif
