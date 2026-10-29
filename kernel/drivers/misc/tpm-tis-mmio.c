/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TCG TIS MMIO transport, adapted from Linux tpm_tis.
 *
 * This implements the TIS locality and FIFO protocol and leaves policy,
 * resource managers, and TPM subcommands to userspace.
 */

#define TAG "tpm-tis-mmio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"tpm-tis.h"

#define TPM_TIS_MEM_LEN                0x5000U
#define TPM_TIS_LOCALITY_COUNT         5U
#define TPM_TIS_TIMEOUT_MS             4000U

#define TPM_ACCESS(_l)                 (0x0000U+((_l)<<12U))
#define TPM_STS(_l)                    (0x0018U+((_l)<<12U))
#define TPM_DATA_FIFO(_l)              (0x0024U+((_l)<<12U))
#define TPM_DID_VID(_l)                (0x0f00U+((_l)<<12U))

#define TPM_ACCESS_VALID               BIT(7)
#define TPM_ACCESS_ACTIVE_LOCALITY     BIT(5)
#define TPM_ACCESS_REQUEST_USE         BIT(1)
#define TPM_STS_VALID                  BIT(7)
#define TPM_STS_COMMAND_READY         BIT(6)
#define TPM_STS_GO                    BIT(5)
#define TPM_STS_DATA_AVAIL            BIT(4)
#define TPM_STS_DATA_EXPECT           BIT(3)

typedef struct tpm_tis_device{
	tpm_tis core;
	device*dev;
	uint8_t*base;
	size_t size;
}tpm_tis_device;

static uint8_t tpm_tis_read8(tpm_tis_device*tpm,unsigned offset){
	return mmio_read8(tpm->base+offset);
}

static uint32_t tpm_tis_read32(tpm_tis_device*tpm,unsigned offset){
	return mmio_read32(tpm->base+offset);
}

static void tpm_tis_write8(tpm_tis_device*tpm,unsigned offset,uint8_t value){
	mmio_write8(tpm->base+offset,value);
}

static int tpm_tis_wait_status(tpm_tis_device*tpm,unsigned locality,uint8_t mask){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_TIMEOUT_MS;
	uint8_t status;
	while(timer_read_milliseconds()<=deadline){
		status=tpm_tis_read8(tpm,TPM_STS(locality));
		if((status&mask)==mask)return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_request_locality(tpm_tis_device*tpm,unsigned locality){
	uint64_t deadline;
	uint8_t access;
	if(unlikely(locality>=TPM_TIS_LOCALITY_COUNT))RET(EINVAL);
	access=tpm_tis_read8(tpm,TPM_ACCESS(locality));
	if((access&(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY|TPM_ACCESS_REQUEST_USE))==
		(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY))return 0;
	tpm_tis_write8(tpm,TPM_ACCESS(locality),TPM_ACCESS_REQUEST_USE);
	deadline=timer_read_milliseconds()+TPM_TIS_TIMEOUT_MS;
	while(timer_read_milliseconds()<=deadline){
		access=tpm_tis_read8(tpm,TPM_ACCESS(locality));
		if((access&(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY|TPM_ACCESS_REQUEST_USE))==
			(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY))return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static void tpm_tis_release_locality(tpm_tis_device*tpm,unsigned locality){
	tpm_tis_write8(tpm,TPM_ACCESS(locality),TPM_ACCESS_ACTIVE_LOCALITY);
}

static int tpm_tis_get_burstcount(tpm_tis_device*tpm,unsigned locality,unsigned*burst){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_TIMEOUT_MS;
	while(timer_read_milliseconds()<=deadline){
		uint32_t status=tpm_tis_read32(tpm,TPM_STS(locality));
		*burst=(unsigned)((status>>8U)&0xffffU);
		if(*burst)return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_fifo_write(tpm_tis_device*tpm,unsigned locality,
	const uint8_t*command,size_t length){
	size_t offset=0;
	uint8_t status;
	int r;
	if(unlikely(!length))RET(EINVAL);
	while(offset+1U<length){
		unsigned burst;
		size_t count;
		if((r=tpm_tis_get_burstcount(tpm,locality,&burst))!=0)return r;
		count=MIN((size_t)burst,length-offset-1U);
		for(size_t i=0;i<count;i++)
			tpm_tis_write8(tpm,TPM_DATA_FIFO(locality),command[offset++]);
		if((r=tpm_tis_wait_status(tpm,locality,TPM_STS_VALID))!=0)return r;
		status=tpm_tis_read8(tpm,TPM_STS(locality));
		if(!(status&TPM_STS_DATA_EXPECT))return EIO;
	}
	tpm_tis_write8(tpm,TPM_DATA_FIFO(locality),command[offset]);
	if((r=tpm_tis_wait_status(tpm,locality,TPM_STS_VALID))!=0)return r;
	status=tpm_tis_read8(tpm,TPM_STS(locality));
	if(status&TPM_STS_DATA_EXPECT)return EIO;
	return 0;
}

static int tpm_tis_fifo_read(tpm_tis_device*tpm,unsigned locality,
	uint8_t*response,size_t length){
	size_t offset=0;
	while(offset<length){
		unsigned burst;
		size_t count;
		int r;
		if((r=tpm_tis_wait_status(tpm,locality,TPM_STS_VALID|TPM_STS_DATA_AVAIL))!=0)
			return r;
		if((r=tpm_tis_get_burstcount(tpm,locality,&burst))!=0)return r;
		count=MIN((size_t)burst,length-offset);
		for(size_t i=0;i<count;i++)
			response[offset++]=mmio_read8(tpm->base+TPM_DATA_FIFO(locality));
	}
	return 0;
}

static int tpm_tis_mmio_submit(void*data,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len){
	tpm_tis_device*tpm=data;
	uint8_t header[10];
	uint8_t status;
	uint32_t reported;
	int r;
	if(unlikely(!tpm||!command||!response||!response_len||
		command_len<10U||command_len>TPM_TIS_MAX_BUFFER))RET(EINVAL);
	*response_len=0;
	r=tpm_tis_request_locality(tpm,0);
	if(r)return r;
	status=tpm_tis_read8(tpm,TPM_STS(0));
	if(!(status&TPM_STS_COMMAND_READY)){
		tpm_tis_write8(tpm,TPM_STS(0),TPM_STS_COMMAND_READY);
		if((r=tpm_tis_wait_status(tpm,0,TPM_STS_VALID|TPM_STS_COMMAND_READY))!=0)
			goto out_release;
	}
	r=tpm_tis_fifo_write(tpm,0,command,command_len);
	if(!r)tpm_tis_write8(tpm,TPM_STS(0),TPM_STS_GO);
	if(!r)r=tpm_tis_fifo_read(tpm,0,header,sizeof(header));
	if(r)goto out_release;
	reported=((uint32_t)header[2]<<24U)|((uint32_t)header[3]<<16U)|
		((uint32_t)header[4]<<8U)|header[5];
	if(reported<sizeof(header)||reported>TPM_TIS_MAX_BUFFER){
		r=EIO;
		goto out_release;
	}
	memcpy(response,header,sizeof(header));
	if(reported>sizeof(header))
		r=tpm_tis_fifo_read(tpm,0,response+sizeof(header),reported-sizeof(header));
	if(!r)r=tpm_tis_wait_status(tpm,0,TPM_STS_VALID);
	if(!r&&tpm_tis_read8(tpm,TPM_STS(0))&TPM_STS_DATA_AVAIL)r=EIO;
	if(!r)*response_len=(size_t)reported;
out_release:
	tpm_tis_write8(tpm,TPM_STS(0),TPM_STS_COMMAND_READY);
	tpm_tis_release_locality(tpm,0);
	return r;
}

static int tpm_tis_probe(device*dev){
	tpm_tis_device*tpm;
	uint32_t did_vid;
	int r;
	if(unlikely(!dev||!(tpm=dev->data)||!dev->res||dev->res->next||
		dev->res->length<TPM_TIS_MEM_LEN||dev->res->length>SIZE_MAX))RET(ENODEV);
	tpm->dev=dev;
	tpm->base=(uint8_t*)(uintptr_t)dev->res->base;
	tpm->size=(size_t)dev->res->length;
	did_vid=tpm_tis_read32(tpm,TPM_DID_VID(0));
	if(did_vid==0U||did_vid==UINT32_MAX)RET(ENODEV);
	r=tpm_tis_register(&tpm->core,dev,"mmio",did_vid,tpm_tis_mmio_submit,tpm);
	return r;
}

static int tpm_tis_remove(device*dev){
	tpm_tis_device*tpm=dev?dev->data:NULL;
	if(!tpm)return EINVAL;
	return tpm_tis_unregister(&tpm->core);
}

static of_match tpm_tis_of_match[]={
	{"at97sc3201",NULL},
	{"atmel,at97sc3204",NULL},
	{"socionext,synquacer-tpm-mmio",NULL},
	{"tcg,tpm-tis-mmio",NULL},
	{NULL,NULL},
};

static driver tpm_tis_driver={
	.id="tpm-tis-mmio",
	.name="TCG TIS MMIO TPM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(tpm_tis_device),
	.of=tpm_tis_of_match,
	.features={.mmio=true,.translatable=true},
	.probe=tpm_tis_probe,
	.remove=tpm_tis_remove,
};

REGISTER_DRIVER(tpm_tis_driver);
