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
	while(wait_for_completion_uninterruptible(&done)!=0)task_yield();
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

static int sd_set_bus_mode(mmc_card*card,uint8_t mode,mmc_timing timing,unsigned clock){
	uint8_t status[64];
	int r;
	if((r=mmc_sd_switch(card,true,0,mode,status)))return r;
	if((status[16]&0xfU)!=mode)return EIO;
	if((r=mmc_set_timing(card->host,timing)))return r;
	return mmc_set_ios(card->host,MIN(card->host->f_max,clock),4,true);
}

static void sd_default_speed(mmc_card*card){
	mmc_host*host=card->host;
	(void)mmc_set_signal_voltage(host, MMC_SIGNAL_VOLTAGE_330);
	(void)mmc_set_timing(host,MMC_TIMING_LEGACY);
	(void)mmc_set_ios(host,MIN(host->f_max,25000000U),4,true);
}

static bool sd_select_uhs_mode(mmc_card*card,uint32_t bus_mode,uint8_t*mode,
	mmc_timing*timing,unsigned*clock)
{
	static const struct{
		unsigned cap;
		uint32_t bit;
		uint8_t mode;
		mmc_timing timing;
		unsigned clock;
	}modes[]={
		{MMC_CAP_UHS_SDR104,BIT(3),3,MMC_TIMING_UHS_SDR104,208000000U},
		{MMC_CAP_UHS_DDR50,BIT(4),4,MMC_TIMING_UHS_DDR50,50000000U},
		{MMC_CAP_UHS_SDR50,BIT(2),2,MMC_TIMING_UHS_SDR50,100000000U},
		{MMC_CAP_UHS_SDR25,BIT(1),1,MMC_TIMING_UHS_SDR25,50000000U},
		{MMC_CAP_UHS_SDR12,BIT(0),0,MMC_TIMING_UHS_SDR12,25000000U},
	};
	mmc_host*host=card->host;
	for(unsigned i=0;i<sizeof(modes)/sizeof(modes[0]);i++){
		if(!(host->caps&modes[i].cap)||!(bus_mode&modes[i].bit))continue;
		if(!mmc_host_supports_timing(host,modes[i].timing))continue;
		*mode=modes[i].mode,*timing=modes[i].timing,*clock=modes[i].clock;
		return true;
	}
	return false;
}

/* Best-effort HS/UHS negotiation; unsupported or failing modes keep working. */
static void sd_negotiate_modes(mmc_card*card){
	mmc_host*host=card->host;
	uint8_t scr[8],status[64],mode;
	uint32_t bus_mode=0;
	mmc_timing timing;
	unsigned clock;
	bool spec3=false;

	if(!mmc_app_send_scr(card,scr))
		spec3=(scr[0]&0xfU)>=2U&&(scr[2]&BIT(7));
	if(mmc_sd_switch(card,false,0,0,status))return;
	bus_mode=status[13];
	if((host->caps&MMC_CAP_SD_HIGHSPEED)&&(bus_mode&BIT(1)))
		(void)sd_set_bus_mode(card,1,MMC_TIMING_SD_HS,50000000U);
	if(!spec3||!(host->caps&MMC_CAP_UHS)||!host->ops->set_signal_voltage)return;
	if(!sd_select_uhs_mode(card,bus_mode,&mode,&timing,&clock))return;
	if(mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_180)){
		sd_default_speed(card);
		return;
	}
	if(sd_set_bus_mode(card,mode,timing,clock)){
		sd_default_speed(card);
		return;
	}
	if((timing==MMC_TIMING_UHS_SDR104||timing==MMC_TIMING_UHS_SDR50)&&
	   mmc_execute_tuning(host,19))sd_default_speed(card);
}

int mmc_sd_identify(mmc_card*card){
	mmc_host*host=card->host;
	uint32_t response[4],csd[4],ocr;
	unsigned width=1,read_len;
	bool version2;
	int r;
	if((r=mmc_set_ios(host,MAX(host->f_min,400000U),1,true))!=0)return r;
	task_msleep(10);
	/* No answer before the card has identified itself means the slot is empty,
	 * not that a card is failing.  Linux reports that case as no medium too. */
	if((r=sd_command(host,0,0,0,NULL))!=0)return r==ETIMEDOUT?ENOMEDIUM:r;
	r=sd_command(host,8,0x1aa,SD_R1,response);
	if(r&&r!=ETIMEDOUT)return r;
	version2=!r;
	if(version2&&(response[0]&0xfffU)!=0x1aaU)return EPROTO;
	for(unsigned i=0;;i++){
		if((r=sd_command(host,55,0,SD_R1,NULL))!=0)return r==ETIMEDOUT?ENOMEDIUM:r;
		if((r=sd_command(host,41,0x00ff8000U|(version2?BIT(30):0),MMC_RSP_PRESENT,response))!=0)
			return r==ETIMEDOUT?ENOMEDIUM:r;
		ocr=response[0];
		if(ocr&BIT(31))break;
		if(i==1000)return ENOMEDIUM;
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
	if((r=mmc_set_ios(host,MIN(host->f_max,25000000U),width,true)))return r;
	sd_negotiate_modes(card);
	return 0;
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
