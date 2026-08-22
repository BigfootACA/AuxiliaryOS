/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TCG TIS MMIO transport, adapted from Linux tpm_tis.
 *
 * This is deliberately a raw TPM command device.  It implements the TIS
 * locality and FIFO protocol and leaves policy, resource managers, and TPM
 * subcommands to userspace.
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
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define TPM_TIS_CHAR_MAJOR             224U
#define TPM_TIS_MAX_BUFFER             4096U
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

typedef struct tpm_tis_device tpm_tis_device;
typedef struct tpm_tis_file tpm_tis_file;

struct tpm_tis_file{
	tpm_tis_device*tpm;
	mutex lock;
	uint8_t response[TPM_TIS_MAX_BUFFER];
	size_t response_len;
	size_t response_pos;
};

struct tpm_tis_device{
	device*dev;
	uint8_t*base;
	size_t size;
	mutex command_lock;
	unsigned index;
	unsigned open_count;
	bool online;
	bool published;
	bool indexed;
	char name[32];
};

static spinlock tpm_tis_index_lock=spinlock_initiator;
static uint32_t tpm_tis_index_map;

static int tpm_tis_alloc_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&tpm_tis_index_lock);
	for(unsigned candidate=0;candidate<32U;candidate++){
		uint32_t mask=(uint32_t)BIT(candidate);
		if(tpm_tis_index_map&mask)continue;
		tpm_tis_index_map|=mask;
		*index=candidate;
		spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
	return ENOSPC;
}

static void tpm_tis_free_index(unsigned index){
	uintn_t flags;
	if(unlikely(index>=32U))return;
	flags=spinlock_lock_irqsave(&tpm_tis_index_lock);
	tpm_tis_index_map&=~(uint32_t)BIT(index);
	spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
}

static uint8_t tpm_tis_read8(tpm_tis_device*tpm,unsigned offset){
	return mmio_read8(tpm->base+offset);
}

static uint32_t tpm_tis_read32(tpm_tis_device*tpm,unsigned offset){
	return mmio_read32(tpm->base+offset);
}

static void tpm_tis_write8(tpm_tis_device*tpm,unsigned offset,uint8_t value){
	mmio_write8(tpm->base+offset,value);
}

static int tpm_tis_wait_status(
	tpm_tis_device*tpm,unsigned locality,uint8_t mask
){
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

static int tpm_tis_get_burstcount(
	tpm_tis_device*tpm,unsigned locality,unsigned*burst
){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_TIMEOUT_MS;
	while(timer_read_milliseconds()<=deadline){
		uint32_t status=tpm_tis_read32(tpm,TPM_STS(locality));
		*burst=(unsigned)((status>>8U)&0xffffU);
		if(*burst)return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_fifo_write(
	tpm_tis_device*tpm,unsigned locality,const uint8_t*command,size_t length
){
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

static int tpm_tis_fifo_read(
	tpm_tis_device*tpm,unsigned locality,uint8_t*response,size_t length
){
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

static int tpm_tis_submit(
	tpm_tis_device*tpm,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len
){
	uint8_t header[10];
	uint8_t status;
	uint32_t reported;
	int r;
	if(unlikely(!tpm||!command||!response||!response_len||
		command_len<10U||command_len>TPM_TIS_MAX_BUFFER))RET(EINVAL);
	if((r=mutex_lock(&tpm->command_lock))!=0)return r;
	*response_len=0;
	r=tpm_tis_request_locality(tpm,0);
	if(r)goto out_unlock;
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
	if(reported>sizeof(header)){
		r=tpm_tis_fifo_read(
			tpm,0,response+sizeof(header),reported-sizeof(header)
		);
	}
	if(!r)r=tpm_tis_wait_status(tpm,0,TPM_STS_VALID);
	if(!r&&tpm_tis_read8(tpm,TPM_STS(0))&TPM_STS_DATA_AVAIL)r=EIO;
	if(!r)*response_len=(size_t)reported;
out_release:
	tpm_tis_write8(tpm,TPM_STS(0),TPM_STS_COMMAND_READY);
	tpm_tis_release_locality(tpm,0);
out_unlock:
	mutex_unlock(&tpm->command_lock);
	return r;
}

static int tpm_tis_open(file*fo,void*argument){
	tpm_tis_device*tpm=argument;
	tpm_tis_file*opened;
	if(unlikely(!fo||!tpm))RET(EINVAL);
	if(unlikely(!(opened=zalloc(sizeof(*opened)))))RET(ENOMEM);
	mutex_init(&opened->lock,"tpm-tis-file");
	mutex_lock(&tpm->command_lock);
	if(!tpm->online){
		mutex_unlock(&tpm->command_lock);
		free(opened);
		RET(ENODEV);
	}
	tpm->open_count++;
	opened->tpm=tpm;
	fo->private=opened;
	mutex_unlock(&tpm->command_lock);
	return 0;
}

static int tpm_tis_close(file*fo){
	tpm_tis_file*opened=fo?fo->private:NULL;
	if(!opened)return 0;
	fo->private=NULL;
	mutex_lock(&opened->tpm->command_lock);
	if(opened->tpm->open_count)opened->tpm->open_count--;
	mutex_unlock(&opened->tpm->command_lock);
	free(opened);
	return 0;
}

static int tpm_tis_write_common(
	tpm_tis_file*opened,const uint8_t*command,size_t length,size_t*writes
){
	size_t declared;
	int r;
	if(writes)*writes=0;
	if(unlikely(!opened||(!command&&length)||length<10U||
		length>TPM_TIS_MAX_BUFFER))RET(EINVAL);
	declared=((size_t)command[2]<<8U)|command[3];
	declared=(declared<<16U)|((size_t)command[4]<<8U)|command[5];
	if(declared!=length)RET(EINVAL);
	mutex_lock(&opened->lock);
	if(opened->response_pos<opened->response_len){
		mutex_unlock(&opened->lock);
		return EBUSY;
	}
	opened->response_len=0;
	opened->response_pos=0;
	r=tpm_tis_submit(opened->tpm,command,length,opened->response,&opened->response_len);
	if(!r&&writes)*writes=length;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_write(file*fo,const void*buffer,size_t length,size_t*writes){
	tpm_tis_file*opened=fo?fo->private:NULL;
	return tpm_tis_write_common(opened,buffer,length,writes);
}

static int tpm_tis_write_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*writes
){
	uint8_t*command;
	int r;
	if(unlikely(!mm||(!buffer&&length)))RET(EFAULT);
	if(unlikely(length<10U||length>TPM_TIS_MAX_BUFFER))RET(EINVAL);
	if(unlikely(!(command=malloc(length))))RET(ENOMEM);
	if(mm_copy_from_user(mm,command,buffer,length)!=0){
		free(command);
		RET(EFAULT);
	}
	r=tpm_tis_write_common(fo?fo->private:NULL,command,length,writes);
	free(command);
	return r;
}

static int tpm_tis_read(file*fo,void*buffer,size_t length,size_t*reads){
	tpm_tis_file*opened=fo?fo->private:NULL;
	size_t count;
	if(reads)*reads=0;
	if(unlikely(!opened||(!buffer&&length)))RET(EINVAL);
	mutex_lock(&opened->lock);
	count=opened->response_pos<opened->response_len?
		MIN(length,opened->response_len-opened->response_pos):0;
	if(count)memcpy(buffer,opened->response+opened->response_pos,count);
	opened->response_pos+=count;
	if(reads)*reads=count;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_read_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*reads
){
	tpm_tis_file*opened=fo?fo->private:NULL;
	size_t count;
	int r=0;
	if(reads)*reads=0;
	if(unlikely(!mm||!opened||(!buffer&&length)))RET(EFAULT);
	mutex_lock(&opened->lock);
	count=opened->response_pos<opened->response_len?
		MIN(length,opened->response_len-opened->response_pos):0;
	if(count&&mm_copy_to_user(mm,buffer,opened->response+opened->response_pos,count)!=0)
		r=EFAULT;
	else opened->response_pos+=count;
	if(reads&&!r)*reads=count;
	mutex_unlock(&opened->lock);
	return r;
}

static uint32_t tpm_tis_poll(file*fo,poll_table*table){
	tpm_tis_file*opened=fo?fo->private:NULL;
	uint32_t events;
	(void)table;
	if(!opened||!opened->tpm)return POLLNVAL;
	mutex_lock(&opened->lock);
	events=opened->response_pos<opened->response_len?POLLIN|POLLRDNORM:POLLOUT;
	mutex_unlock(&opened->lock);
	return events;
}

static int tpm_tis_set_pos(file*fo,off_t position){
	tpm_tis_file*opened=fo?fo->private:NULL;
	int r=0;
	if(unlikely(!opened||position<0))RET(EINVAL);
	mutex_lock(&opened->lock);
	if((uint64_t)position>opened->response_len)r=EINVAL;
	else opened->response_pos=(size_t)position;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_get_pos(file*fo,off_t*position){
	tpm_tis_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!position))RET(EINVAL);
	mutex_lock(&opened->lock);
	*position=(off_t)opened->response_pos;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_get_size(file*fo,size_t*size){
	tpm_tis_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!size))RET(EINVAL);
	mutex_lock(&opened->lock);
	*size=opened->response_len;
	mutex_unlock(&opened->lock);
	return 0;
}

static const file_operations tpm_tis_fops={
	.open=tpm_tis_open,
	.close=tpm_tis_close,
	.read=tpm_tis_read,
	.write=tpm_tis_write,
	.read_user=tpm_tis_read_user,
	.write_user=tpm_tis_write_user,
	.poll=tpm_tis_poll,
	.set_pos=tpm_tis_set_pos,
	.get_pos=tpm_tis_get_pos,
	.get_size=tpm_tis_get_size,
};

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
	mutex_init(&tpm->command_lock,"tpm-tis-command");
	if((r=tpm_tis_alloc_index(&tpm->index))!=0)return r;
	tpm->indexed=true;
	r=snprintf(tpm->name,sizeof(tpm->name),"tpm%u",tpm->index);
	if(r<0||(size_t)r>=sizeof(tpm->name)){
		r=EOVERFLOW;
		goto fail_index;
	}
	if((r=devfs_register(
		tpm->name,FILE_CHAR,makedev(TPM_TIS_CHAR_MAJOR,tpm->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&tpm_tis_fops,tpm
	))!=0)goto fail_index;
	tpm->online=true,tpm->published=true;
	dev_info(dev,"TCG TIS TPM 0x%08x at 0x%"FMT_HN" as /dev/%s",did_vid,
		(uintn_t)tpm->base,tpm->name);
	return 0;
fail_index:
	tpm_tis_free_index(tpm->index);
	tpm->indexed=false;
	return r;
}

static int tpm_tis_remove(device*dev){
	tpm_tis_device*tpm=dev?dev->data:NULL;
	int r;
	if(!tpm)return EINVAL;
	mutex_lock(&tpm->command_lock);
	if(tpm->open_count){
		mutex_unlock(&tpm->command_lock);
		return EBUSY;
	}
	tpm->online=false;
	mutex_unlock(&tpm->command_lock);
	if(tpm->published){
		r=devfs_unregister(tpm->name,FILE_CHAR,makedev(TPM_TIS_CHAR_MAJOR,tpm->index));
		if(r&&r!=ENODEV)return r;
		tpm->published=false;
	}
	if(tpm->indexed){
		tpm_tis_free_index(tpm->index);
		tpm->indexed=false;
	}
	return 0;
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
