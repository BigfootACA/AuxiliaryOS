/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* eMMC identification, CSD and EXT_CSD decoding. */
#define TAG "mmc-card"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/storage/mmc.h>

#define MMC_CSD_STRUCTURE_MASK 3U
#define MMC_EXT_CSD_REV 192U
#define MMC_EXT_CSD_STRUCTURE 194U
#define MMC_EXT_CSD_CARD_TYPE 196U
#define MMC_EXT_CSD_BUS_WIDTH 183U
#define MMC_EXT_CSD_HS_TIMING 185U
#define MMC_EXT_CSD_STROBE_SUPPORT 184U
#define MMC_EXT_CSD_CMDQ_MODE_EN 15U
#define MMC_EXT_CSD_CMDQ_DEPTH 307U
#define MMC_EXT_CSD_CMDQ_SUPPORT 308U
#define MMC_EXT_CSD_CMDQ_SUPPORTED BIT(0)
#define MMC_EXT_CSD_GENERIC_CMD6_TIME 248U
#define MMC_EXT_CSD_SEC_CNT 212U
#define MMC_EXT_CSD_HC_ERASE_GRP_SIZE 224U
#define MMC_EXT_CSD_SEC_FEATURE_SUPPORT 231U
#define MMC_EXT_CSD_SEC_ER_EN BIT(0)
#define MMC_EXT_CSD_SEC_GB_CL_EN BIT(4)
#define MMC_EXT_CSD_DISCARD_REV 6U
#define MMC_BLOCK_SIZE 512U
#define MMC_EXT_CSD_BUS_WIDTH_8 2U
#define MMC_EXT_CSD_BUS_WIDTH_4 1U
#define MMC_EXT_CSD_BUS_WIDTH_1 0U
#define MMC_EXT_CSD_DDR_BUS_WIDTH_8 6U
#define MMC_EXT_CSD_DDR_BUS_WIDTH_4 5U
#define MMC_EXT_CSD_BUS_WIDTH_STROBE BIT(7)
#define MMC_EXT_CSD_TIMING_HS 1U
#define MMC_EXT_CSD_TIMING_HS200 2U
#define MMC_EXT_CSD_TIMING_HS400 3U
#define MMC_CARD_TYPE_HS_26 BIT(0)
#define MMC_CARD_TYPE_HS_52 BIT(1)
#define MMC_CARD_TYPE_DDR_1_8V BIT(2)
#define MMC_CARD_TYPE_DDR_1_2V BIT(3)
#define MMC_CARD_TYPE_HS200_1_8V BIT(4)
#define MMC_CARD_TYPE_HS400_1_8V BIT(6)
#define MMC_CARD_TYPE_HS400_1_2V BIT(7)

static uint32_t mmc_csd_bits(const uint32_t*response,unsigned start,unsigned count){
	unsigned word=3-start/32,shift=start%32;
	uint64_t value=response[word]>>shift;
	if(shift+count>32)value|=(uint64_t)response[word-1]<<(32-shift);
	return value&((UINT64_C(1)<<count)-1);
}

static int mmc_decode_csd(mmc_card*card,const uint32_t*csd){
	unsigned structure=mmc_csd_bits(csd,126,2);
	uint64_t bytes;
	if(structure==0||structure>MMC_CSD_STRUCTURE_EXT){
		log_error("unrecognised CSD structure %u",structure);
		return EINVAL;
	}
	card->csd_structure=structure;
	/* Legacy capacity in bytes; structure 3 carries it in EXT_CSD instead. */
	bytes=((uint64_t)mmc_csd_bits(csd,62,12)+1)<<
		(mmc_csd_bits(csd,47,3)+2);
	card->csd_capacity=bytes/MMC_BLOCK_SIZE;
	return 0;
}

static void mmc_decode_ext_csd(mmc_card*card,const uint8_t*ext){
	uint32_t sectors;
	card->ext_csd_rev=ext[MMC_EXT_CSD_REV];
	card->card_type_bits=ext[MMC_EXT_CSD_CARD_TYPE];
	card->strobe_support=!!ext[MMC_EXT_CSD_STROBE_SUPPORT];
	/* HC_ERASE_GRP_SIZE is expressed in 512 KiB units (1024 sectors). */
	card->erase_group_size=(uint32_t)ext[MMC_EXT_CSD_HC_ERASE_GRP_SIZE]<<10;
	card->trim_support=!!(ext[MMC_EXT_CSD_SEC_FEATURE_SUPPORT]&MMC_EXT_CSD_SEC_GB_CL_EN);
	/* CMD38 argument 0x3 is DISCARD; eMMC v4.5+ advertises it in software. */
	card->discard_support=card->ext_csd_rev>=MMC_EXT_CSD_DISCARD_REV;
	card->secure_erase_support=!!(ext[MMC_EXT_CSD_SEC_FEATURE_SUPPORT]&MMC_EXT_CSD_SEC_ER_EN);
	card->cmdq_support=false;
	card->cmdq_depth=0;
	if(card->ext_csd_rev>=8U){
		card->cmdq_support=!!(ext[MMC_EXT_CSD_CMDQ_SUPPORT]&
				      MMC_EXT_CSD_CMDQ_SUPPORTED);
		card->cmdq_depth=(ext[MMC_EXT_CSD_CMDQ_DEPTH]&0x1fU)+1U;
		if(card->cmdq_depth<=2U)card->cmdq_support=false;
	}
	sectors=(uint32_t)ext[MMC_EXT_CSD_SEC_CNT]|
		((uint32_t)ext[MMC_EXT_CSD_SEC_CNT+1]<<8)|
		((uint32_t)ext[MMC_EXT_CSD_SEC_CNT+2]<<16)|
		((uint32_t)ext[MMC_EXT_CSD_SEC_CNT+3]<<24);
	if(card->ext_csd_rev>=2&&sectors){
		card->capacity=sectors;
		/* Only cards above 2 GiB are required to use sector addressing. */
		card->byte_addressed=sectors<=MMC_SECTOR_MODE_SECTORS;
	}else{
		card->capacity=card->csd_capacity;
		card->byte_addressed=true;
	}
}

static int mmc_validate_ext_csd(mmc_card*card,const uint8_t*ext){
	if(card->ext_csd_rev>=2&&card->csd_structure==MMC_CSD_STRUCTURE_EXT&&
	   ext[MMC_EXT_CSD_STRUCTURE]>2){
		log_error("unsupported EXT_CSD structure %u",
			  ext[MMC_EXT_CSD_STRUCTURE]);
		return EINVAL;
	}
	if(!card->capacity){
		log_error("eMMC reports no capacity");
		return EINVAL;
	}
	if(card->byte_addressed&&card->capacity>UINT32_MAX/MMC_BLOCK_SIZE){
		log_error("byte-addressed capacity is too large");
		return EOVERFLOW;
	}
	return 0;
}

static uint32_t mmc_cmd6_timeout(const mmc_card*card){
	unsigned timeout=card->ext_csd?card->ext_csd[MMC_EXT_CSD_GENERIC_CMD6_TIME]:0;
	return timeout?timeout:1000U;
}

static bool mmc_ext_csd_read_only_equal(const uint8_t*a,const uint8_t*b){
	if(a[MMC_EXT_CSD_REV]!=b[MMC_EXT_CSD_REV]||
	   a[MMC_EXT_CSD_STRUCTURE]!=b[MMC_EXT_CSD_STRUCTURE]||
	   a[MMC_EXT_CSD_CARD_TYPE]!=b[MMC_EXT_CSD_CARD_TYPE])return false;
	for(unsigned i=0;i<4;i++)
		if(a[MMC_EXT_CSD_SEC_CNT+i]!=b[MMC_EXT_CSD_SEC_CNT+i])return false;
	return true;
}

static int mmc_select_bus_width(mmc_card*card,unsigned*selected){
	static const struct{
		unsigned width;
		uint8_t ext;
	}widths[]={
		{8,MMC_EXT_CSD_BUS_WIDTH_8},
		{4,MMC_EXT_CSD_BUS_WIDTH_4},
	};
	mmc_host*host=card->host;
	uint8_t*check;
	int r;
	*selected=0;
	if(!(host->caps&(MMC_CAP_4_BIT_DATA|MMC_CAP_8_BIT_DATA)))return 0;
	if(!(check=malloc(MMC_EXT_CSD_SIZE)))return ENOMEM;
	for(unsigned i=0;i<sizeof(widths)/sizeof(widths[0]);i++){
		if(!(host->caps&(widths[i].width==8?MMC_CAP_8_BIT_DATA:MMC_CAP_4_BIT_DATA)))
			continue;
		r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,widths[i].ext,
			     mmc_cmd6_timeout(card),false);
		if(!r&&!(r=mmc_set_ios(host,host->ios_clock?:MMC_IDENTIFY_CLOCK,
					 widths[i].width,true)))
			r=mmc_send_ext_csd(card,check);
		if(!r&&mmc_ext_csd_read_only_equal(card->ext_csd,check)){
			*selected=widths[i].width;
			break;
		}
		(void)mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,MMC_EXT_CSD_BUS_WIDTH_1,
				 mmc_cmd6_timeout(card),false);
		(void)mmc_set_ios(host,host->ios_clock?:MMC_IDENTIFY_CLOCK,1,true);
	}
	free(check);
	return 0;
}

static void mmc_fallback_speed(mmc_card*card){
	mmc_host*host=card->host;
	host->enhanced_strobe=false;
	(void)mmc_switch(card,MMC_EXT_CSD_HS_TIMING,0,
			 mmc_cmd6_timeout(card),false);
	(void)mmc_set_timing(host,MMC_TIMING_LEGACY);
	(void)mmc_set_ios(host,MIN(host->f_max,26000000U),
			  host->ios_bus_width?:1,true);
}

static int mmc_check_status(mmc_card*card){
	uint32_t status;
	int r;
	if((r=mmc_send_status(card,&status)))return r;
	return status&MMC_STATUS_SWITCH_ERROR?EBADMSG:0;
}

static void mmc_select_hs(mmc_card*card){
	mmc_host*host=card->host;
	unsigned clock;
	int r;
	if(!(host->caps&MMC_CAP_MMC_HIGHSPEED))return;
	if(!(card->card_type_bits&(MMC_CARD_TYPE_HS_26|MMC_CARD_TYPE_HS_52)))return;
	if(!mmc_host_supports_timing(host,MMC_TIMING_MMC_HS))return;
	clock=card->card_type_bits&MMC_CARD_TYPE_HS_52?52000000U:26000000U;
	r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,
		     MMC_EXT_CSD_TIMING_HS,mmc_cmd6_timeout(card),true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,clock),
			    host->ios_bus_width?:1,true);
	if(r)mmc_fallback_speed(card);
}

static void mmc_select_hs_ddr(mmc_card*card){
	mmc_host*host=card->host;
	unsigned width=host->ios_bus_width?:1;
	uint8_t ext;
	int r;
	if(!(host->caps&MMC_CAP_MMC_DDR52))return;
	if(!(card->card_type_bits&MMC_CARD_TYPE_DDR_1_8V))
		return;
	if(width!=4&&width!=8)return;
	if(!mmc_host_supports_timing(host,MMC_TIMING_MMC_DDR52))return;
	if((card->card_type_bits&MMC_CARD_TYPE_DDR_1_8V)&&
	   mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_180)){
		(void)mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_330);
		return;
	}
	ext=width==8?MMC_EXT_CSD_DDR_BUS_WIDTH_8:MMC_EXT_CSD_DDR_BUS_WIDTH_4;
	r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,
		     ext,mmc_cmd6_timeout(card),true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_DDR52);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,52000000U),width,true);
	if(r){
		uint8_t single=width==8?MMC_EXT_CSD_BUS_WIDTH_8:MMC_EXT_CSD_BUS_WIDTH_4;
		(void)mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,single,
				 mmc_cmd6_timeout(card),false);
		mmc_fallback_speed(card);
	}
}

/* Returns 1 when active, 0 when inapplicable, -EIO after a failed switch. */
static int mmc_select_hs200(mmc_card*card){
	mmc_host*host=card->host;
	unsigned width=host->ios_bus_width?:1;
	int r;
	if(!(host->caps&MMC_CAP_MMC_HS200))return 0;
	if(!(card->card_type_bits&MMC_CARD_TYPE_HS200_1_8V))return 0;
	if(!mmc_host_supports_timing(host,MMC_TIMING_MMC_HS200))return 0;
	if(width!=4&&width!=8)return 0;
	if(mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_180)){
		(void)mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_330);
		return 0;
	}
	r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,MMC_EXT_CSD_TIMING_HS200,
		     mmc_cmd6_timeout(card),true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS200);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,200000000U),width,true);
	if(!r)r=mmc_execute_tuning(host,21);
	if(r){
		mmc_fallback_speed(card);
		return -EIO;
	}
	return 1;
}

/* Returns 0 when active, a negative error after a failed switch. */
static int mmc_select_hs400(mmc_card*card){
	mmc_host*host=card->host;
	unsigned width=host->ios_bus_width?:1;
	uint32_t timeout=mmc_cmd6_timeout(card);
	int r;
	if(!(host->caps&MMC_CAP_MMC_HS400))return 0;
	if(!(card->card_type_bits&MMC_CARD_TYPE_HS400_1_8V))return 0;
	if(width!=8||!mmc_host_supports_timing(host,MMC_TIMING_MMC_HS400))
		return 0;
	host->enhanced_strobe=false;
	r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,MMC_EXT_CSD_TIMING_HS,
		     timeout,true);
	if(!r&&host->ops->hs400_downgrade)
		r=host->ops->hs400_downgrade(host);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,52000000U),width,true);
	if(!r)r=mmc_check_status(card);
	if(!r&&host->ops->hs400_prepare)r=host->ops->hs400_prepare(host);
	if(!r)r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,
			   MMC_EXT_CSD_DDR_BUS_WIDTH_8,timeout,false);
	if(!r)r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,
			   MMC_EXT_CSD_TIMING_HS400,timeout,true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS400);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,200000000U),width,true);
	if(!r&&host->ops->hs400_complete)
		r=host->ops->hs400_complete(host);
	if(!r)r=mmc_check_status(card);
	return r?-EIO:1;
}

/* Returns 0 when active, a negative error after a failed switch. */
static int mmc_select_hs400es(mmc_card*card){
	mmc_host*host=card->host;
	unsigned width=host->ios_bus_width?:1;
	uint32_t timeout=mmc_cmd6_timeout(card);
	int r;
	if(!(host->caps&MMC_CAP_MMC_HS400ES))return 0;
	if(!(card->card_type_bits&MMC_CARD_TYPE_HS400_1_8V)||
	   !card->strobe_support)return 0;
	if(width!=8||!mmc_host_supports_timing(host,MMC_TIMING_MMC_HS400))
		return 0;
	if(mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_180)){
		(void)mmc_set_signal_voltage(host,MMC_SIGNAL_VOLTAGE_330);
		return -EIO;
	}
	r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,MMC_EXT_CSD_BUS_WIDTH_8,
		     timeout,false);
	if(!r)r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,MMC_EXT_CSD_TIMING_HS,
			   timeout,true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,52000000U),width,true);
	if(!r)r=mmc_check_status(card);
	if(!r)r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,
			   MMC_EXT_CSD_DDR_BUS_WIDTH_8|
			   MMC_EXT_CSD_BUS_WIDTH_STROBE,timeout,false);
	if(!r){
		host->enhanced_strobe=true;
		if(host->ops->set_enhanced_strobe)
			r=host->ops->set_enhanced_strobe(host,true);
	}
	if(!r)r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,
			   MMC_EXT_CSD_TIMING_HS400,timeout,true);
	if(!r)r=mmc_set_timing(host,MMC_TIMING_MMC_HS400);
	if(!r)r=mmc_set_ios(host,MIN(host->f_max,200000000U),width,true);
	if(!r&&host->ops->hs400_complete)
		r=host->ops->hs400_complete(host);
	if(!r)r=mmc_check_status(card);
	if(r)host->enhanced_strobe=false;
	return r?-EIO:1;
}

/* Bring a failed HS400 card back to a validated HS200 or legacy mode. */
static void mmc_recover_hs200(mmc_card*card){
	mmc_host*host=card->host;
	unsigned width=host->ios_bus_width?:1;
	uint32_t timeout=mmc_cmd6_timeout(card);
	int r;
	host->enhanced_strobe=false;
	if((r=mmc_set_ios(host,MIN(host->f_max,52000000U),width,true)))
		goto legacy;
	if((r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,MMC_EXT_CSD_TIMING_HS,
			 timeout,true)))goto legacy;
	if(host->ops->hs400_downgrade)
		(void)host->ops->hs400_downgrade(host);
	if((host->caps&MMC_CAP_MMC_DDR52)&&
	   (r=mmc_set_timing(host,MMC_TIMING_MMC_DDR52)))goto legacy;
	if((r=mmc_check_status(card)))goto legacy;
	if((r=mmc_switch(card,MMC_EXT_CSD_BUS_WIDTH,MMC_EXT_CSD_BUS_WIDTH_8,
			 timeout,true)))goto legacy;
	if((r=mmc_set_timing(host,MMC_TIMING_MMC_HS)))goto legacy;
	if((r=mmc_check_status(card)))goto legacy;
	if((r=mmc_switch(card,MMC_EXT_CSD_HS_TIMING,
			 MMC_EXT_CSD_TIMING_HS200,timeout,true)))goto legacy;
	if((r=mmc_set_timing(host,MMC_TIMING_MMC_HS200)))goto legacy;
	if((r=mmc_check_status(card)))goto legacy;
	if((r=mmc_set_ios(host,MIN(host->f_max,200000000U),width,true)))
		goto legacy;
	if(!mmc_execute_tuning(host,21))return;
legacy:
	mmc_fallback_speed(card);
}

/*
 * Command queueing changes the command path for every later request, so it is
 * only enabled when the host provides a complete CQE request path. A failed
 * switch leaves the card in its already validated legacy mode.
 */
static void mmc_enable_cmdq(mmc_card*card){
	mmc_host*host=card->host;
	uint32_t timeout;
	int r;
	card->cmdq_enabled=false;
	if(!card->cmdq_support)return;
	if(!(host->caps&MMC_CAP_MMC_CMDQ)||!host->ops->cmdq_enable){
		log_info("eMMC CMDQ present but the host path is unavailable");
		return;
	}
	timeout=mmc_cmd6_timeout(card);
	if((r=mmc_switch(card,MMC_EXT_CSD_CMDQ_MODE_EN,1,timeout,false))){
		log_warn("CMDQ enable failed: %s; staying in legacy mode",
			 strerror(r));
		goto disable;
	}
	card->cmdq_enabled=true;
	if(!(r=host->ops->cmdq_enable(host)))return;
	log_warn("CMDQ host enable failed: %s; reverting",strerror(r));
	(void)mmc_switch(card,MMC_EXT_CSD_CMDQ_MODE_EN,0,timeout,false);
disable:
	card->cmdq_enabled=false;
	card->cmdq_support=false;
	card->cmdq_depth=0;
}

int mmc_mmc_identify(mmc_card*card){
	mmc_host*host;
	uint8_t*ext_csd;
	uint32_t cid[4],csd[4],ocr=0;
	unsigned width;
	int hs400;
	int r;
	if(unlikely(!card||!(host=card->host)))return EINVAL;
	ext_csd=malloc(MMC_EXT_CSD_SIZE);
	if(!ext_csd)return ENOMEM;
	card->type=MMC_CARD_TYPE_MMC;
	card->rca=MMC_DEFAULT_RCA;
	card->block_size=MMC_BLOCK_SIZE;
	/* Identify at 400 kHz on one data line before any speed negotiation. */
	if((r=mmc_set_ios(host,MMC_IDENTIFY_CLOCK,1,true)))goto out;
	usleep(1000);
	if((r=mmc_go_idle(host))||
	   (r=mmc_send_op_cond(host,MMC_OCR_VDD_MASK|MMC_OCR_SECTOR_MODE,&ocr))||
	   (r=mmc_all_send_cid(host,cid))){
		(void)mmc_set_ios(host,0,1,false);
		goto out;
	}
	card->ocr=ocr;
	memcpy(card->raw_cid,cid,sizeof(cid));
	if((r=mmc_set_relative_addr(card))||
	   (r=mmc_send_csd(card,csd))){
		(void)mmc_set_ios(host,0,1,false);
		goto out;
	}
	memcpy(card->raw_csd,csd,sizeof(csd));
	if((r=mmc_decode_csd(card,csd)))goto power_off;
	if((r=mmc_select_card(card)))goto power_off;
	if((r=mmc_send_ext_csd(card,ext_csd)))goto power_off;
	mmc_decode_ext_csd(card,ext_csd);
	if((r=mmc_validate_ext_csd(card,ext_csd)))goto power_off;
	card->ext_csd=ext_csd;
	if((r=mmc_select_bus_width(card,&width)))goto power_off;
	mmc_select_hs(card);
	r=mmc_select_hs200(card);
	if(r==1){
		hs400=mmc_select_hs400es(card);
		if(!hs400)hs400=mmc_select_hs400(card);
		if(hs400<0)mmc_recover_hs200(card);
	}else if(r==0)mmc_select_hs_ddr(card);
	mmc_enable_cmdq(card);
	return 0;
	power_off:
	(void)mmc_set_ios(host,0,1,false);
	out:
	free(ext_csd);
	return r;
}

int mmc_mmc_init(mmc_host*host){
	mmc_card*card;
	int r;
	if(unlikely(!host||host->card))return EINVAL;
	if(!(card=mmc_alloc_card(host)))return errno?:ENOMEM;
	if((r=mmc_mmc_identify(card))){
		/* A failed probe leaves no card reference behind. */
		mmc_free_card(card);
		return r;
	}
	return 0;
}
