/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "qemu-fwcfg"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/qemu_fwcfg.h>

#define FWCFG_DATA       0x00
#define FWCFG_SELECTOR   0x08
#define FWCFG_SIGNATURE  0x0000
#define FWCFG_ID         0x0001
#define FWCFG_FILE_DIR   0x0019
#define FWCFG_MAX_FILES  4096

struct fwcfg_state{
	void*base;
	uint32_t id;
	size_t count;
	qemu_fwcfg_file*files;
	spinlock lock;
};

static struct fwcfg_state fwcfg={.lock=spinlock_initiator};

static uint16_t cpu_to_be16(uint16_t value){
	return (uint16_t)((value>>8)|(value<<8));
}

static uint16_t get_be16(const uint8_t*data){
	return (uint16_t)(((uint16_t)data[0]<<8)|data[1]);
}

static uint32_t get_be32(const uint8_t*data){
	return ((uint32_t)data[0]<<24)|((uint32_t)data[1]<<16)|
	       ((uint32_t)data[2]<<8)|data[3];
}

static uint32_t get_le32(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|
	       ((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}

static void fwcfg_read_locked(uint16_t selector,uint32_t offset,void*buffer,size_t length){
	uint8_t*dst=buffer;
	size_t i;
	mmio_write16((uint8_t*)fwcfg.base+FWCFG_SELECTOR,cpu_to_be16(selector));
	for(i=0;i<offset;i++)mmio_read8((uint8_t*)fwcfg.base+FWCFG_DATA);
	for(i=0;i<length;i++)dst[i]=mmio_read8((uint8_t*)fwcfg.base+FWCFG_DATA);
}

bool qemu_fwcfg_ready(void){
	return fwcfg.base!=NULL;
}

uint32_t qemu_fwcfg_id(void){
	return fwcfg.id;
}

size_t qemu_fwcfg_file_count(void){
	return fwcfg.count;
}

const qemu_fwcfg_file*qemu_fwcfg_file_at(size_t index){
	return index<fwcfg.count?&fwcfg.files[index]:NULL;
}

const qemu_fwcfg_file*qemu_fwcfg_find(const char*name){
	size_t i;
	if(unlikely(!name))return NULL;
	for(i=0;i<fwcfg.count;i++)if(!strcmp(fwcfg.files[i].name,name))return &fwcfg.files[i];
	return NULL;
}

int qemu_fwcfg_read(uint16_t selector,uint32_t offset,void*buffer,size_t length){
	if(unlikely(!fwcfg.base))RET(ENODEV);
	if(unlikely(!buffer&&length))RET(EINVAL);
	spinlock_lock(&fwcfg.lock);
	fwcfg_read_locked(selector,offset,buffer,length);
	spinlock_unlock(&fwcfg.lock);
	return 0;
}

int qemu_fwcfg_read_file(const char*name,uint32_t offset,void*buffer,size_t length){
	const qemu_fwcfg_file*file;
	if(unlikely(!(file=qemu_fwcfg_find(name))))RET(ENOENT);
	if(unlikely(offset>file->size||length>file->size-offset))RET(EINVAL);
	return qemu_fwcfg_read(file->selector,offset,buffer,length);
}

static int fwcfg_load_directory(void){
	uint8_t count_data[4],entry[64];
	qemu_fwcfg_file*files;
	uint32_t count,i;
	fwcfg_read_locked(FWCFG_FILE_DIR,0,count_data,sizeof(count_data));
	count=get_be32(count_data);
	if(unlikely(count>FWCFG_MAX_FILES))RET(E2BIG);
	if(!count)return 0;
	if(unlikely(!(files=zalloc((size_t)count*sizeof(*files)))))RET(ENOMEM);
	for(i=0;i<count;i++){
		fwcfg_read_locked(FWCFG_FILE_DIR,4+i*sizeof(entry),entry,sizeof(entry));
		files[i].size=get_be32(entry);
		files[i].selector=get_be16(entry+4);
		memcpy(files[i].name,entry+8,QEMU_FWCFG_NAME_LEN);
		files[i].name[QEMU_FWCFG_NAME_LEN]=0;
		if(unlikely(!memchr(files[i].name,0,QEMU_FWCFG_NAME_LEN))){
			free(files);
			RET(EINVAL);
		}
	}
	fwcfg.files=files;
	fwcfg.count=count;
	return 0;
}

static int fwcfg_probe(device*dev){
	uint8_t signature[4],id[4];
	device_mem*res;
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(!(res=dev->res)||res->length<0x0a))RET(ENODEV);
	if(unlikely(fwcfg.base))RET(EBUSY);
	fwcfg.base=(void*)(uintn_t)res->base;
	spinlock_lock(&fwcfg.lock);
	fwcfg_read_locked(FWCFG_SIGNATURE,0,signature,sizeof(signature));
	if(memcmp(signature,"QEMU",sizeof(signature))){
		spinlock_unlock(&fwcfg.lock);
		fwcfg.base=NULL;
		RET(ENODEV);
	}
	fwcfg_read_locked(FWCFG_ID,0,id,sizeof(id));
	fwcfg.id=get_le32(id);
	r=fwcfg_load_directory();
	spinlock_unlock(&fwcfg.lock);
	if(unlikely(r)){
		fwcfg.base=NULL;
		return r;
	}
	dev_info(dev,"fw-cfg id 0x%08x with %"FMT_S" files",fwcfg.id,fwcfg.count);
	return 0;
}

static of_match fwcfg_of_match[]={
	{"qemu,fw-cfg-mmio",NULL},
	{NULL,NULL},
};

static driver fwcfg_driver={
	.id       = "qemu-fwcfg",
	.name     = "QEMU Firmware Configuration",
	.type     = DRIVER_GENERIC,
	.probe    = fwcfg_probe,
	.of       = fwcfg_of_match,
	.features = {
		.mmio = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(fwcfg_driver);
