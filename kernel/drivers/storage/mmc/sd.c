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

int mmc_sd_identify(mmc_card*card){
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

int mmc_sd_attach(mmc_host*host){
	mmc_card*card;
	int r,present;
	if(!host||host->card)return EINVAL;
	if(!host->max_blk_count)return EINVAL;
	if(!host->non_removable){
		if(!(present=mmc_get_cd(host)))return ENOMEDIUM;
		if(present!=1)return present;
	}
	if(!(card=mmc_alloc_card(host)))return errno?:ENOMEM;
	if((r=mmc_sd_identify(card))){
		mmc_free_card(card);
		(void)mmc_set_ios(host,0,1,false);
		return r;
	}
	if((r=mmc_card_block_attach(card))){
		mmc_free_card(card);
		(void)mmc_set_ios(host,0,1,false);
		return r;
	}
	return 0;
}

int mmc_sd_detach(mmc_host*host){
	mmc_card*card;
	int r;
	if(!host||!(card=host->card))return 0;
	if((r=mmc_card_block_detach(card)))return r;
	mmc_free_card(card);
	return 0;
}
