/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mmc-sd"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/storage/mmc.h>
#include<kernel/storage/block.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

#define SD_R1 (MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_OPCODE)
#define SD_R2 (MMC_RSP_PRESENT|MMC_RSP_CRC|MMC_RSP_136)
#define SD_BUFFER_BLOCKS 64U

typedef struct mmc_sd_disk{
	mmc_card*card;
	gendisk disk;
	request_queue queue;
	mutex lock;
	uint8_t*buffer;
}mmc_sd_disk;

static unsigned sd_next_disk;

static unsigned sd_max_blocks(mmc_host*host){
	unsigned blocks=MIN(SD_BUFFER_BLOCKS,host->max_blk_count);
	/* A zero request-size limit leaves only the block-count limit. */
	if(host->max_req_size)blocks=MIN(blocks,host->max_req_size/512U);
	return blocks;
}

static void sd_command_done(mmc_request*request){
	complete(request->private);
}

static int sd_command(mmc_host*host,unsigned opcode,uint32_t arg,uint32_t flags,uint32_t*response){
	completion done;
	mmc_command command={.opcode=opcode,.arg=arg,.flags=flags};
	mmc_request request={.cmd=&command,.done=sd_command_done,.private=&done};
	int r;
	completion_init(&done,"sd-command");
	if((r=mmc_submit_request(host,&request))!=0)return r;
	wait_for_completion(&done);
	if(command.error)return command.error;
	if(opcode==55&&!(command.resp[0]&BIT(5)))return ENOTSUP;
	if((flags&MMC_RSP_OPCODE)&&!(flags&MMC_RSP_136)&&opcode!=3&&opcode!=8&&
	   (command.resp[0]&0xfff9a000U))return EIO;
	if(response)memcpy(response,command.resp,sizeof(command.resp));
	return 0;
}

static uint32_t sd_bits(const uint32_t*response,unsigned start,unsigned count){
	unsigned word=3-start/32,shift=start%32;
	uint64_t value=response[word]>>shift;
	if(shift+count>32)value|=(uint64_t)response[word-1]<<(32-shift);
	return value&((UINT64_C(1)<<count)-1);
}

static int sd_identify(mmc_card*card){
	mmc_host*host=card->host;
	uint32_t response[4],csd[4],ocr;
	unsigned width=1,read_len;
	bool version2;
	int r;
	if((r=mmc_set_ios(host,MAX(host->f_min,400000U),1,true))!=0)return r;
	task_msleep(10);
	if((r=sd_command(host,0,0,0,NULL))!=0)return r;
	r=sd_command(host,8,0x1aa,SD_R1,response);
	if(r&&r!=ETIMEDOUT)return r;
	version2=!r;
	if(version2&&(response[0]&0xfffU)!=0x1aaU)return EPROTO;
	for(unsigned i=0;;i++){
		if((r=sd_command(host,55,0,SD_R1,NULL))!=0)return r;
		if((r=sd_command(host,41,0x00ff8000U|(version2?BIT(30):0),MMC_RSP_PRESENT,response))!=0)return r;
		ocr=response[0];
		if(ocr&BIT(31))break;
		if(i==1000)return ETIMEDOUT;
		task_msleep(1);
	}
	if((r=sd_command(host,2,0,SD_R2,NULL))!=0)return r;
	if((r=sd_command(host,3,0,SD_R1,response))!=0)return r;
	card->rca=response[0]>>16;
	if(!card->rca)return EPROTO;
	if((r=sd_command(host,9,card->rca<<16,SD_R2,csd))!=0)return r;
	card->byte_addressed=!(ocr&BIT(30));
	switch(sd_bits(csd,126,2)){
	case 0:
		read_len=sd_bits(csd,80,4);
		if(read_len<9||read_len>11||!card->byte_addressed)return EPROTO;
		card->capacity=((uint64_t)sd_bits(csd,62,12)+1)<<(sd_bits(csd,47,3)+2+read_len-9);
		break;
	case 1:
		if(card->byte_addressed)return EPROTO;
		card->capacity=((uint64_t)sd_bits(csd,48,22)+1)*1024;
		break;
	default:return ENOTSUP;
	}
	if((r=sd_command(host,7,card->rca<<16,SD_R1|MMC_RSP_BUSY,NULL))!=0)return r;
	if(card->byte_addressed&&(r=sd_command(host,16,512,SD_R1,NULL))!=0)return r;
	if(host->bus_width>=4){
		if((r=sd_command(host,55,card->rca<<16,SD_R1,NULL))!=0)return r;
		if((r=sd_command(host,6,2,SD_R1,NULL))!=0)return r;
		width=4;
	}
	return mmc_set_ios(host,MIN(host->f_max,25000000U),width,true);
}

static int sd_submit(gendisk*disk,bio*request){
	mmc_sd_disk*sd=disk?disk->private:NULL;
	size_t position=0;
	unsigned limit;
	int r=0;
	if(!sd||!request||request->bytes%512)return EINVAL;
	if(request->op!=BIO_READ){
		bio_endio(request,request->op==BIO_FLUSH?0:EROFS);
		return 0;
	}
	if(!(limit=sd_max_blocks(sd->card->host))){bio_endio(request,EINVAL);return 0;}
	if((r=mutex_lock_uninterruptible(&sd->lock))!=0)return r;
	while(position<request->bytes){
		unsigned blocks=MIN((request->bytes-position)/512,limit);
		size_t bytes=blocks*512U,offset=0,copied=0;
		if((r=mmc_read_blocks(sd->card,request->sector+position/512,blocks,sd->buffer))!=0)break;
		for(size_t i=0;i<request->vec_count&&copied<bytes;i++){
			bio_vec*vec=&request->vecs[i];
			if(position+copied>=offset+vec->len){offset+=vec->len;continue;}
			size_t skip=position+copied-offset,part=MIN(bytes-copied,vec->len-skip);
			memcpy((uint8_t*)vec->data+skip,sd->buffer+copied,part);
			copied+=part,offset+=vec->len;
		}
		if(copied!=bytes){r=EIO;break;}
		position+=bytes;
	}
	mutex_unlock(&sd->lock);
	bio_endio(request,r);
	return 0;
}

static const block_device_operations sd_disk_ops={.submit=sd_submit};

int mmc_sd_attach(mmc_host*host){
	mmc_sd_disk*sd;
	mmc_card*card;
	unsigned index;
	int r,present;
	if(!host||host->card)return EINVAL;
	if(!sd_max_blocks(host))return EINVAL;
	present=mmc_get_cd(host);
	if(!present)return ENOMEDIUM;
	if(present!=1)return present;
	if(!(card=mmc_alloc_card(host)))return errno?:ENOMEM;
	card->type=MMC_CARD_TYPE_SD;
	if(!(sd=zalloc(sizeof(*sd)))){mmc_free_card(card);return ENOMEM;}
	sd->card=card,card->priv=sd;
	if((r=sd_identify(card))!=0)goto fail;
	if(!(sd->buffer=malloc(SD_BUFFER_BLOCKS*512U))){r=ENOMEM;goto fail;}
	index=__atomic_fetch_add(&sd_next_disk,1,__ATOMIC_RELAXED);
	if(index>255){r=ENOSPC;goto fail;}
	mutex_init(&sd->lock,"sd-disk");
	blk_queue_init(&sd->queue);
	snprintf(sd->disk.name,sizeof(sd->disk.name),"mmcblk%u",index);
	sd->disk.dev=makedev(179,index*16);
	sd->disk.capacity=card->capacity;
	sd->disk.logical_block_size=512;
	sd->disk.removable=true;
	/* Firmware volumes need reads; native SD writes are not exposed yet. */
	sd->disk.read_only=true,card->read_only=true;
	sd->disk.queue=&sd->queue;
	sd->disk.ops=&sd_disk_ops;
	sd->disk.private=sd;
	if((r=add_disk(&sd->disk))!=0)goto fail;
	dev_info(host->dev,"%s: SD card, %"FMT_U64" sectors (read-only)",sd->disk.name,card->capacity);
	return 0;
fail:
	free(sd->buffer),free(sd);
	mmc_free_card(card);
	(void)mmc_set_ios(host,0,1,false);
	return r;
}

int mmc_sd_detach(mmc_host*host){
	mmc_sd_disk*sd;
	int r;
	if(!host||!host->card)return 0;
	sd=host->card->priv;
	if(!sd)return EINVAL;
	if((r=del_disk(&sd->disk))!=0)return r;
	mmc_free_card(sd->card);
	free(sd->buffer),free(sd);
	return 0;
}
