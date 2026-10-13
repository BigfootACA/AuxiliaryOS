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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/dma.h>
#include"qemu-fwcfg.h"
#include<platform.h>

#define FWCFG_DATA       0x00
#define FWCFG_SELECTOR   0x08
#define FWCFG_DMA        0x10
#define FWCFG_SIGNATURE  0x0000
#define FWCFG_ID         0x0001
#define FWCFG_FILE_DIR   0x0019
#define FWCFG_MAX_FILES  4096
#define FWCFG_MAX_CLIENTS 8
#define FWCFG_ID_DMA     BIT(1)
#define FWCFG_DMA_ERROR  BIT(0)
#define FWCFG_DMA_SELECT BIT(3)
#define FWCFG_DMA_WRITE  BIT(4)
#define FWCFG_DMA_SPINS  1000000

typedef struct cdecl_attr_packed fwcfg_dma_access{
	uint32_t control;
	uint32_t length;
	uint64_t address;
}fwcfg_dma_access;

_Static_assert(sizeof(fwcfg_dma_access)==16,"QEMU fw_cfg DMA ABI");

struct fwcfg_state{
	device*dev;
	void*base;
	fwcfg_dma_access*dma_access;
	dma_addr_t dma_access_address;
	uint32_t id;
	size_t count;
	qemu_fwcfg_file*files;
	qemu_fwcfg_client*clients[FWCFG_MAX_CLIENTS];
	size_t client_count;
	spinlock lock;
	bool handoff_closed;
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

static int fwcfg_write_locked(uint16_t selector,const void*buffer,size_t length){
	uint32_t control,status;
	dma_addr_t payload;
	if(unlikely(!(fwcfg.id&FWCFG_ID_DMA)||!fwcfg.dma_access))RET(ENOTSUP);
	if(unlikely(length>UINT32_MAX))RET(E2BIG);
	if(!length)return 0;
	if(unlikely((payload=dma_map_single(
	fwcfg.dev,(void*)buffer,length,DMA_TO_DEVICE
	))==UINT64_MAX))RET(EFAULT);
	control=((uint32_t)selector<<16)|FWCFG_DMA_SELECT|FWCFG_DMA_WRITE;
	fwcfg.dma_access->control=__builtin_bswap32(control);
	fwcfg.dma_access->length=__builtin_bswap32((uint32_t)length);
	fwcfg.dma_access->address=__builtin_bswap64(payload);
	dma_sync_single_for_device(
		fwcfg.dev,fwcfg.dma_access_address,
		sizeof(*fwcfg.dma_access),DMA_BIDIRECTIONAL
	);
	mem_barrier();
#if UINTN_MAX > UINT32_MAX
	mmio_write64(
		(uint8_t*)fwcfg.base+FWCFG_DMA,
		__builtin_bswap64(fwcfg.dma_access_address)
	);
#else
	mmio_write32(
		(uint8_t*)fwcfg.base+FWCFG_DMA+4,
		__builtin_bswap32((uint32_t)fwcfg.dma_access_address)
	);
#endif
	status=control;
	for(size_t i=0;i<FWCFG_DMA_SPINS;i++){
		dma_sync_single_for_cpu(
			fwcfg.dev,fwcfg.dma_access_address,
			sizeof(*fwcfg.dma_access),DMA_BIDIRECTIONAL
		);
		status=__builtin_bswap32(
			((volatile fwcfg_dma_access*)fwcfg.dma_access)->control
		);
		if(status==0||status&FWCFG_DMA_ERROR)break;
		cpu_relax();
	}
	dma_unmap_single(fwcfg.dev,payload,length,DMA_TO_DEVICE);
	if(unlikely(status&FWCFG_DMA_ERROR))RET(EIO);
	if(unlikely(status!=0))RET(ETIMEDOUT);
	return 0;
}

bool qemu_fwcfg_ready(void){
	bool ready;
	spinlock_lock(&fwcfg.lock);
	ready=fwcfg.dev!=NULL;
	spinlock_unlock(&fwcfg.lock);
	return ready;
}

uint32_t qemu_fwcfg_id(void){
	uint32_t id;
	spinlock_lock(&fwcfg.lock);
	id=fwcfg.dev?fwcfg.id:0;
	spinlock_unlock(&fwcfg.lock);
	return id;
}

size_t qemu_fwcfg_file_count(void){
	size_t count;
	spinlock_lock(&fwcfg.lock);
	count=fwcfg.dev?fwcfg.count:0;
	spinlock_unlock(&fwcfg.lock);
	return count;
}

const qemu_fwcfg_file*qemu_fwcfg_file_at(size_t index){
	const qemu_fwcfg_file*file=NULL;
	spinlock_lock(&fwcfg.lock);
	if(fwcfg.dev&&index<fwcfg.count)file=&fwcfg.files[index];
	spinlock_unlock(&fwcfg.lock);
	return file;
}

const qemu_fwcfg_file*qemu_fwcfg_find(const char*name){
	const qemu_fwcfg_file*file=NULL;
	size_t i;
	if(unlikely(!name))return NULL;
	spinlock_lock(&fwcfg.lock);
	if(fwcfg.dev)for(i=0;i<fwcfg.count;i++)
		if(!strcmp(fwcfg.files[i].name,name)){
			file=&fwcfg.files[i];
			break;
		}
	spinlock_unlock(&fwcfg.lock);
	return file;
}

int qemu_fwcfg_read(uint16_t selector,uint32_t offset,void*buffer,size_t length){
	int r=0;
	if(unlikely(!buffer&&length))RET(EINVAL);
	spinlock_lock(&fwcfg.lock);
	if(unlikely(!fwcfg.dev||!fwcfg.base))r=ENODEV;
	else if(fwcfg.handoff_closed)r=EBUSY;
	else fwcfg_read_locked(selector,offset,buffer,length);
	spinlock_unlock(&fwcfg.lock);
	return r;
}

int qemu_fwcfg_read_file(const char*name,uint32_t offset,void*buffer,size_t length){
	const qemu_fwcfg_file*file;
	if(unlikely(!(file=qemu_fwcfg_find(name))))RET(ENOENT);
	if(unlikely(offset>file->size||length>file->size-offset))RET(EINVAL);
	return qemu_fwcfg_read(file->selector,offset,buffer,length);
}

int qemu_fwcfg_write(uint16_t selector,const void*buffer,size_t length){
	int r;
	if(unlikely(!buffer&&length))RET(EINVAL);
	spinlock_lock(&fwcfg.lock);
	if(unlikely(!fwcfg.dev||!fwcfg.base))r=ENODEV;
	else if(fwcfg.handoff_closed)r=EBUSY;
	else r=fwcfg_write_locked(selector,buffer,length);
	spinlock_unlock(&fwcfg.lock);
	return r;
}

int qemu_fwcfg_write_file(const char*name,const void*buffer,size_t length){
	const qemu_fwcfg_file*file;
	if(unlikely(!(file=qemu_fwcfg_find(name))))RET(ENOENT);
	if(unlikely(length!=file->size))RET(EINVAL);
	return qemu_fwcfg_write(file->selector,buffer,length);
}

static int qemu_fwcfg_client_register_impl(qemu_fwcfg_client*client){
	device*dev;
	int r=0;
	if(unlikely(!client||!client->ready))RET(EINVAL);
	spinlock_lock(&fwcfg.lock);
	if(unlikely(client->registered))r=EALREADY;
	else if(unlikely(fwcfg.client_count>=FWCFG_MAX_CLIENTS))r=ENOSPC;
	else{
		fwcfg.clients[fwcfg.client_count++]=client;
		client->registered=true;
	}
	dev=fwcfg.dev;
	spinlock_unlock(&fwcfg.lock);
	if(!r&&dev)r=client->ready(dev);
	return r;
}

int qemu_fwcfg_client_register(qemu_fwcfg_client*client){
	int error=device_handoff_mutation_begin();
	if(error)return error;
	error=qemu_fwcfg_client_register_impl(client);
	device_handoff_mutation_end();
	return error;
}

static bool fwcfg_dma_idle(void){
	if(!fwcfg.dma_access)return true;
	dma_sync_single_for_cpu(fwcfg.dev,fwcfg.dma_access_address,sizeof(*fwcfg.dma_access),DMA_BIDIRECTIONAL);
	uint32_t status=__builtin_bswap32(((volatile fwcfg_dma_access*)fwcfg.dma_access)->control);
	return !(status&~FWCFG_DMA_ERROR);
}

static int fwcfg_handoff_prepare(device_handoff_participant*participant,void**prepared){
	(void)participant;
	int error=0;
	spinlock_lock(&fwcfg.lock);
	if(fwcfg.dev){
		/* File-backed scanout outlives the synchronous control DMA. Require
		 * its consumer in the transaction before retiring this supplier. */
		for(size_t i=0;i<fwcfg.count;i++)if(!strcmp(fwcfg.files[i].name,"etc/ramfb")){
			bool covered=false;
			for(size_t j=0;j<fwcfg.client_count;j++){
				qemu_fwcfg_client*client=fwcfg.clients[j];
				if(client->dma_file&&!strcmp(client->dma_file,fwcfg.files[i].name)&&client->handoff&&client->handoff->registered)
					covered=true;
			}
			if(!covered)error=ENOTSUP;
		}
		if(fwcfg.handoff_closed||!fwcfg_dma_idle())error=EBUSY;
		if(!error)*prepared=fwcfg.dev;
	}
	spinlock_unlock(&fwcfg.lock);
	return error;
}

static int fwcfg_handoff_drain(device_handoff_participant*participant,void*prepared){
	(void)participant;
	if(!prepared)return 0;
	spinlock_lock(&fwcfg.lock);
	fwcfg.handoff_closed=true;
	int error=prepared==fwcfg.dev&&fwcfg_dma_idle()?0:EBUSY;
	spinlock_unlock(&fwcfg.lock);
	return error;
}

static void fwcfg_handoff_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	if(!prepared)return;
	spinlock_lock(&fwcfg.lock);
	fwcfg.handoff_closed=false;
	spinlock_unlock(&fwcfg.lock);
}

static void fwcfg_handoff_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static int fwcfg_handoff_stop(device_handoff_participant*participant,void*prepared){
	(void)participant;
	if(!prepared)return 0;
	spinlock_lock(&fwcfg.lock);
	bool stopped=prepared==fwcfg.dev&&fwcfg.handoff_closed&&fwcfg_dma_idle();
	if(stopped)__atomic_store_n(&fwcfg.dev->dma_stopped,true,__ATOMIC_RELEASE);
	spinlock_unlock(&fwcfg.lock);
	if(!stopped)return EBUSY;
	return dma_shutdown_unmap(prepared);
}

static bool fwcfg_handoff_owns_dma(device_handoff_participant*participant,void*prepared,device*owner){
	(void)participant;
	return prepared&&prepared==owner;
}

static const device_handoff_ops fwcfg_handoff_ops={
	.prepare=fwcfg_handoff_prepare,
	.drain=fwcfg_handoff_drain,
	.rollback=fwcfg_handoff_rollback,
	.release=fwcfg_handoff_release,
	.stop=fwcfg_handoff_stop,
	.owns_dma=fwcfg_handoff_owns_dma,
};

static device_handoff_participant fwcfg_handoff_participant={.name="qemu-fwcfg",.ops=&fwcfg_handoff_ops};

device_handoff_participant*qemu_fwcfg_handoff_supplier(void){
	return &fwcfg_handoff_participant;
}

static void fwcfg_handoff_register(void){
	int error=device_handoff_register(&fwcfg_handoff_participant);
	PANIC_IF(error,"fw_cfg handoff registration failed: %d",error);
}

KERNEL_CONSTRUCTOR(fwcfg_handoff_register);

static void fwcfg_notify_clients(device*dev){
	qemu_fwcfg_client*clients[FWCFG_MAX_CLIENTS];
	size_t count;
	spinlock_lock(&fwcfg.lock);
	count=fwcfg.client_count;
	memcpy(clients,fwcfg.clients,count*sizeof(*clients));
	spinlock_unlock(&fwcfg.lock);
	for(size_t i=0;i<count;i++){
		int r=clients[i]->ready(dev);
		if(r&&r!=EALREADY&&r!=ENODEV&&r!=ENOENT)
			dev_warn(dev,"fw-cfg client attach failed: %s",strerror(r));
	}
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
	spinlock_lock(&fwcfg.lock);
	if(unlikely(fwcfg.base)){
		spinlock_unlock(&fwcfg.lock);
		RET(EBUSY);
	}
	fwcfg.base=(void*)(uintn_t)res->base;
	spinlock_unlock(&fwcfg.lock);
	/* The device is not published as ready yet, so this probe owns the port. */
	fwcfg_read_locked(FWCFG_SIGNATURE,0,signature,sizeof(signature));
	if(memcmp(signature,"QEMU",sizeof(signature))){
		spinlock_lock(&fwcfg.lock);
		fwcfg.base=NULL;
		spinlock_unlock(&fwcfg.lock);
		RET(ENODEV);
	}
	fwcfg_read_locked(FWCFG_ID,0,id,sizeof(id));
	fwcfg.id=get_le32(id);
	if((fwcfg.id&FWCFG_ID_DMA)&&res->length>=FWCFG_DMA+sizeof(uint64_t))
		fwcfg.dma_access=dma_alloc_coherent(
			dev,sizeof(*fwcfg.dma_access),&fwcfg.dma_access_address
		);
	r=fwcfg_load_directory();
	if(unlikely(r)){
		if(fwcfg.dma_access)dma_free_coherent(
			dev,sizeof(*fwcfg.dma_access),fwcfg.dma_access,
			fwcfg.dma_access_address
		);
		fwcfg.dma_access=NULL,fwcfg.dma_access_address=UINT64_MAX;
		spinlock_lock(&fwcfg.lock);
		fwcfg.base=NULL;
		spinlock_unlock(&fwcfg.lock);
		return r;
	}
	spinlock_lock(&fwcfg.lock);
	fwcfg.dev=dev;
	spinlock_unlock(&fwcfg.lock);
	dev_info(dev,"fw-cfg id 0x%08x with %"FMT_S" files",fwcfg.id,fwcfg.count);
	if((fwcfg.id&FWCFG_ID_DMA)&&!fwcfg.dma_access)
		dev_warn(dev,"fw-cfg DMA interface is unavailable");
	fwcfg_notify_clients(dev);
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
