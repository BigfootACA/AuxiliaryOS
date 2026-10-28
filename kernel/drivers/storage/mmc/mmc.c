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
#define MMC_EXT_CSD_SEC_CNT 212U
#define MMC_BLOCK_SIZE 512U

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

int mmc_mmc_identify(mmc_card*card){
	mmc_host*host;
	uint8_t*ext_csd;
	uint32_t cid[4],csd[4],ocr=0;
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
