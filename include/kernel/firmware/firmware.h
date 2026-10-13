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
#include<stddef.h>
#include<stdint.h>

typedef struct device device;
typedef struct file file;

typedef struct firmware{
	const uint8_t*data;
	size_t size;
	void*allocation;
	file*source;
}firmware;

/* Relative names are resolved below /lib/firmware and /usr/lib/firmware. */
extern int request_firmware(const firmware**out,const char*name,device*dev);
extern int request_firmware_into_buf(
	const firmware**out,const char*name,device*dev,void*buffer,size_t capacity
);
extern int request_firmware_into_buf_relative(
	const firmware*reference,const firmware**out,const char*name,
	device*dev,void*buffer,size_t capacity
);
extern void release_firmware(const firmware*fw);

#endif
