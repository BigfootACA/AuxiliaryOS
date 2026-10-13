/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_DRIVER_QEMU_FWCFG_H
#define _KERNEL_DRIVER_QEMU_FWCFG_H
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

#define QEMU_FWCFG_NAME_LEN 56

typedef struct device device;
typedef struct qemu_fwcfg_client qemu_fwcfg_client;
struct device_handoff_participant;
typedef struct qemu_fwcfg_file{
	uint32_t size;
	uint16_t selector;
	char name[QEMU_FWCFG_NAME_LEN+1];
}qemu_fwcfg_file;

struct qemu_fwcfg_client{
	int(*ready)(device*dev);
	/* Persistent DMA file consumers provide their own retirement participant. */
	const char*dma_file;
	struct device_handoff_participant*handoff;
	bool registered;
};

extern bool qemu_fwcfg_ready(void);
extern uint32_t qemu_fwcfg_id(void);
extern size_t qemu_fwcfg_file_count(void);
extern const qemu_fwcfg_file*qemu_fwcfg_file_at(size_t index);
extern const qemu_fwcfg_file*qemu_fwcfg_find(const char*name);
extern int qemu_fwcfg_read(uint16_t selector,uint32_t offset,void*buffer,size_t length);
extern int qemu_fwcfg_read_file(const char*name,uint32_t offset,void*buffer,size_t length);
extern int qemu_fwcfg_write(uint16_t selector,const void*buffer,size_t length);
/* Named writes replace the complete file from offset zero. */
extern int qemu_fwcfg_write_file(const char*name,const void*buffer,size_t length);
extern int qemu_fwcfg_client_register(qemu_fwcfg_client*client);
extern struct device_handoff_participant*qemu_fwcfg_handoff_supplier(void);

#ifdef __cplusplus
}
#endif
#endif
