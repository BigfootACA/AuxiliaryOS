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

static int sd_command(mmc_host*host,unsigned opcode,uint32_t arg,uint32_t flags,uint32_t*response){
	mmc_command command={.opcode=opcode,.arg=arg,.flags=flags};
	mmc_request request={.cmd=&command};
	int r;
	if((r=mmc_wait_for_req(host,&request))!=0)return r;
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

static bool sd_host_uhs(mmc_host*host){
	return (host->caps&MMC_CAP_UHS)&&host->bus_width>=4&&host->ops->set_timing&&
		host->ops->set_signal_voltage&&host->ops->card_busy;
}

/* The only way back from 1.8 V signalling. */
static void sd_power_cycle(mmc_host*host){
	(void)mmc_set_ios(host,0,1,false);
	(void)mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_330);
	(void)mmc_set_timing(host,MMC_TIMING_LEGACY);
	task_msleep(10);
}

/* The card holds its data lines low from CMD11 until it runs them at 1.8 V. */
static int sd_switch_voltage(mmc_host*host){
	int r;
	if((r=sd_command(host,11,0,SD_R1,NULL)))return r;
	task_msleep(1);
	if(!mmc_card_busy(host))return EAGAIN;
	if((r=mmc_set_ios(host,0,1,true)))return r;
	if((r=mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_180)))return r;
	task_msleep(10);
	if((r=mmc_set_ios(host,MAX(host->f_min,400000U),1,true)))return r;
	task_msleep(1);
	return mmc_card_busy(host)?EAGAIN:0;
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

/* The UHS modes need 1.8 V and high speed 3.3 V. At 3.3 V a failing mode keeps the default one. */
static int sd_negotiate_modes(mmc_card*card,bool low){
	mmc_host*host=card->host;
	uint8_t status[64],mode;
	uint32_t bus_mode;
	mmc_timing timing;
	unsigned clock;
	int r;

	if((r=mmc_sd_switch(card,false,0,0,status)))return low?r:0;
	bus_mode=status[13];
	if(!low){
		if((host->caps&MMC_CAP_SD_HIGHSPEED)&&(bus_mode&BIT(1)))
			(void)sd_set_bus_mode(card,1,MMC_TIMING_SD_HS,50000000U);
		return 0;
	}
	if(!sd_select_uhs_mode(card,bus_mode,&mode,&timing,&clock))return 0;
	if((r=sd_set_bus_mode(card,mode,timing,clock)))return r;
	if(timing==MMC_TIMING_UHS_SDR104||timing==MMC_TIMING_UHS_SDR50)
		return mmc_execute_tuning(host,19);
	return 0;
}

static int sd_identify(mmc_card*card,bool uhs,bool*low){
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
		if((r=sd_command(host,41,0x00ff8000U|(version2?BIT(30)|(uhs?BIT(24):0):0),MMC_RSP_PRESENT,response))!=0)
			return r==ETIMEDOUT?ENOMEDIUM:r;
		ocr=response[0];
		if(ocr&BIT(31))break;
		if(i==1000)return ENOMEDIUM;
		task_msleep(1);
	}
	if(uhs&&version2&&(ocr&BIT(30))&&(ocr&BIT(24))){
		*low=true;
		if((r=sd_switch_voltage(host)))return r;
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
	return sd_negotiate_modes(card,*low);
}

int mmc_sd_identify(mmc_card*card){
	mmc_host*host=card->host;
	bool low=false;
	int r;
	if(host->signal_voltage!=MMC_SIGNAL_VOLTAGE_330)sd_power_cycle(host);
	r=sd_identify(card,sd_host_uhs(host),&low);
	if(!r||!low)return r;
	log_warn("1.8 V card failed: %s, trying 3.3 V",strerror(r));
	sd_power_cycle(host);
	low=false;
	return sd_identify(card,false,&low);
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
