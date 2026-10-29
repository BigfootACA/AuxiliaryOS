/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC inline encryption through the shared ICE block. */

#include "sdhci-msm.h"
#include <kernel/storage/block.h>

#define QCOM_SDCC_NONCQ_CRYPTO_PARM 0x70U
#define QCOM_SDCC_NONCQ_CRYPTO_DUN 0x74U
#define QCOM_SDCC_HC_VENDOR_SPECIFIC_FUNC4 0x260U
#define QCOM_SDCC_DISABLE_CRYPTO BIT(15)
#define QCOM_SDCC_CRYPTO_GENERAL_ENABLE BIT(1)
#define QCOM_SDCC_CRYPTO_MAX_DUN_BYTES 4U
#define QCOM_SDCC_CRYPTO_NONCQE_SLOTS 32U
#define QCOM_SDCC_CRYPTO_PARAM_CE BIT(8)
#define QCOM_SDCC_CRYPTO_PARAM_SLOT_MASK 0xffU

static int qcom_sdhci_crypto_program(blk_crypto_profile*profile,
				     const blk_crypto_key*key,unsigned slot){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_program_key(sdhci->ice,slot,key);
}

static int qcom_sdhci_crypto_evict(blk_crypto_profile*profile,
				   const blk_crypto_key*key,unsigned slot){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	(void)key;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_evict_key(sdhci->ice,slot);
}

static int qcom_sdhci_crypto_derive(
	blk_crypto_profile*profile,const uint8_t*ephemeral_key,
	size_t ephemeral_key_size,uint8_t secret[BLK_CRYPTO_SW_SECRET_SIZE]
){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_derive_sw_secret(sdhci->ice,ephemeral_key,
					 ephemeral_key_size,secret);
}

static int qcom_sdhci_crypto_import(
	blk_crypto_profile*profile,const uint8_t*raw_key,size_t raw_key_size,
	uint8_t long_term_key[BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE]
){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_import_key(sdhci->ice,raw_key,raw_key_size,long_term_key);
}

static int qcom_sdhci_crypto_generate(
	blk_crypto_profile*profile,
	uint8_t long_term_key[BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE]
){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_generate_key(sdhci->ice,long_term_key);
}

static int qcom_sdhci_ice_prepare_key(
	blk_crypto_profile*profile,const uint8_t*long_term_key,
	size_t long_term_key_size,
	uint8_t ephemeral_key[BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE]
){
	qcom_sdhci*sdhci=profile?profile->private:NULL;
	if(!sdhci||!sdhci->ice)return ENODEV;
	return qcom_ice_prepare_key(sdhci->ice,long_term_key,long_term_key_size,
				    ephemeral_key);
}

static const blk_crypto_ll_ops qcom_sdhci_crypto_ops={
	.keyslot_program=qcom_sdhci_crypto_program,
	.keyslot_evict=qcom_sdhci_crypto_evict,
	.derive_sw_secret=qcom_sdhci_crypto_derive,
	.import_key=qcom_sdhci_crypto_import,
	.generate_key=qcom_sdhci_crypto_generate,
	.prepare_key=qcom_sdhci_ice_prepare_key,
};

/* SDHCI exposes a single 32-bit DUN; wider values cannot be truncated. */
int qcom_sdhci_crypto_check_dun(const mmc_crypto_ctx*crypto){
	if(!crypto||!crypto->valid)return EINVAL;
	if(!crypto->data_unit_size)return EINVAL;
	if(crypto->dun_bytes>QCOM_SDCC_CRYPTO_MAX_DUN_BYTES)return EOVERFLOW;
	if(crypto->dun[0]>UINT32_MAX)return EOVERFLOW;
	return 0;
}

void qcom_sdhci_crypto_write_config(qcom_sdhci*sdhci,
				   const mmc_crypto_ctx*crypto){
	uint32_t program=0;
	if(!sdhci||!sdhci->cqe_base)return;
	if(crypto&&crypto->valid){
		program=QCOM_SDCC_CRYPTO_PARAM_CE|
			(crypto->slot_index&QCOM_SDCC_CRYPTO_PARAM_SLOT_MASK);
	}
	qcom_cqe_write32(sdhci,QCOM_SDCC_NONCQ_CRYPTO_PARM,program);
	if(program)
		qcom_cqe_write32(sdhci,QCOM_SDCC_NONCQ_CRYPTO_DUN,
				 (uint32_t)crypto->dun[0]);
	mem_barrier();
}

static void qcom_sdhci_crypto_enable_once(qcom_sdhci*sdhci){
	uint32_t config;
	if(sdhci->crypto_enabled_once)return;
	config=qcom_read32(sdhci,QCOM_SDCC_HC_VENDOR_SPECIFIC_FUNC4);
	qcom_write32(sdhci,QCOM_SDCC_HC_VENDOR_SPECIFIC_FUNC4,
		     config&~QCOM_SDCC_DISABLE_CRYPTO);
	if(sdhci->cqe_base){
		config=qcom_cqe_read32(sdhci,CQHCI_CFG);
		qcom_cqe_write32(sdhci,CQHCI_CFG,
				 config|QCOM_SDCC_CRYPTO_GENERAL_ENABLE);
	}
	sdhci->crypto_enabled_once=true;
}

int qcom_sdhci_crypto_prepare(mmc_host*host,mmc_request*mrq){
	qcom_sdhci*sdhci=container_of(host,qcom_sdhci,host);
	mmc_crypto_ctx*crypto=mrq&&mrq->data?mrq->data->crypto:NULL;
	int r;
	if(!sdhci->crypto_initialized)return ENOTSUP;
	/* The queued data path is not wired yet; never mis-program it. */
	if(sdhci->cqe_initialized&&sdhci->cqe.enabled)return ENOTSUP;
	if(!crypto||!crypto->valid)return 0;
	if((r=qcom_sdhci_crypto_check_dun(crypto)))return r;
	qcom_sdhci_crypto_enable_once(sdhci);
	qcom_sdhci_crypto_write_config(sdhci,crypto);
	return 0;
}

void qcom_sdhci_crypto_finish(mmc_host*host,mmc_request*mrq,bool success){
	qcom_sdhci*sdhci=container_of(host,qcom_sdhci,host);
	(void)mrq,(void)success;
	if(!sdhci->crypto_initialized)return;
	/* A plaintext request must not inherit the previous CE and keyslot. */
	qcom_sdhci_crypto_write_config(sdhci,NULL);
}

blk_crypto_profile*qcom_sdhci_crypto_profile(mmc_host*host){
	qcom_sdhci*sdhci=container_of(host,qcom_sdhci,host);
	return sdhci->crypto_initialized?&sdhci->crypto:NULL;
}

int qcom_sdhci_crypto_init(device*dev,qcom_sdhci*sdhci){
	unsigned slots=QCOM_SDCC_CRYPTO_NONCQE_SLOTS;
	unsigned modes=0;
	unsigned key_types;
	uint32_t ccap;
	int r;
	if(unlikely(!dev||!sdhci))return EINVAL;
	if(sdhci->crypto_initialized)return 0;
	if(sdhci->cqe_base&&sdhci->cqe_length>=CQHCI_CCAP+sizeof(uint32_t)){
		ccap=qcom_cqe_read32(sdhci,CQHCI_CCAP);
		if(ccap&0xffU)slots=((ccap>>8)&0xffU)+1U;
	}
	errno=0,sdhci->ice=qcom_ice_get(dev);
	if(!sdhci->ice){
		r=errno?:ENOTSUP;
		if(r==ENOENT)return ENOTSUP;
		if(r==ENOTSUP||r==ENODEV)return ENOTSUP;
		return r;
	}
	key_types=qcom_ice_get_supported_key_type(sdhci->ice);
	if(!key_types){
		qcom_ice_put(sdhci->ice),sdhci->ice=NULL;
		return ENOTSUP;
	}
	if((r=blk_crypto_profile_init(&sdhci->crypto,slots)))goto fail;
	sdhci->crypto_initialized=true;
	sdhci->crypto.ll_ops=qcom_sdhci_crypto_ops;
	sdhci->crypto.private=sdhci;
	sdhci->crypto.max_dun_bytes_supported=QCOM_SDCC_CRYPTO_MAX_DUN_BYTES;
	sdhci->crypto.key_types_supported=key_types;
	if(sdhci->cqe_base&&sdhci->cqe_length>=CQHCI_CRYPTOCAP+sizeof(uint32_t)){
		ccap=qcom_cqe_read32(sdhci,CQHCI_CCAP);
		for(unsigned i=0;i<(ccap&0xffU);i++){
			uint32_t entry=qcom_cqe_read32(sdhci,
						      CQHCI_CRYPTOCAP+
						      i*sizeof(uint32_t));
			if((entry&0xffU)!=CQHCI_CRYPTO_ALG_AES_XTS||
			   ((entry>>16)&0xffU)!=CQHCI_CRYPTO_KEY_SIZE_256)
				continue;
			modes|=((entry>>8)&0xffU)*512U;
		}
	}
	/* Non-CQE ICE always supports AES-256-XTS with a 4 KiB data unit. */
	if(!modes)modes=4096U;
	sdhci->crypto.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=modes;
	sdhci->host.caps|=MMC_CAP_MMC_CRYPTO;
	return 0;
fail:
	qcom_ice_put(sdhci->ice),sdhci->ice=NULL;
	return r;
}

int qcom_sdhci_crypto_release(qcom_sdhci *sdhci)
{
	int first = 0;
	int r;

	if (!sdhci)
		return 0;
	if (sdhci->crypto_initialized) {
		r = blk_crypto_profile_destroy(&sdhci->crypto);
		if (!r) {
			sdhci->crypto_initialized = false;
			sdhci->host.caps &= ~MMC_CAP_MMC_CRYPTO;
		} else {
			first = r;
		}
	}
	if (sdhci->ice) {
		r = qcom_ice_suspend(sdhci->ice);
		if (r && r != ENODEV && !first)
			first = r;
		qcom_ice_put(sdhci->ice);
		sdhci->ice = NULL;
	}
	return first;
}
