/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-tpdm"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>

#define TPDM_DSB_CR 0x780U
#define TPDM_DSB_TIER 0x784U
#define TPDM_DSB_TPR(n) (0x788U+4U*(n))
#define TPDM_DSB_TPMR(n) (0x7a8U+4U*(n))
#define TPDM_DSB_XPR(n) (0x7c8U+4U*(n))
#define TPDM_DSB_XPMR(n) (0x7e8U+4U*(n))
#define TPDM_DSB_EDCR(n) (0x808U+4U*(n))
#define TPDM_DSB_EDCMR(n) (0x848U+4U*(n))
#define TPDM_DSB_MSR(n) (0x980U+4U*(n))

#define TPDM_CMB_CR 0xa00U
#define TPDM_CMB_TIER 0xa04U
#define TPDM_CMB_TPR(n) (0xa08U+4U*(n))
#define TPDM_CMB_TPMR(n) (0xa10U+4U*(n))
#define TPDM_CMB_XPR(n) (0xa18U+4U*(n))
#define TPDM_CMB_XPMR(n) (0xa20U+4U*(n))
#define TPDM_CMB_MSR(n) (0xa80U+4U*(n))

#define TPDM_ITATBCNTRL 0xef0U
#define TPDM_ITCNTRL 0xf00U

#define TPDM_DSB_CR_ENABLE BIT(0)
#define TPDM_DSB_CR_PERFORMANCE BIT(1)
#define TPDM_DSB_CR_HPSEL (0x1fU<<2)
#define TPDM_DSB_CR_TEST_MODE (3U<<9)
#define TPDM_DSB_CR_TRIGGER_TYPE BIT(12)
#define TPDM_DSB_TIER_PATTERN_TIMESTAMP BIT(0)
#define TPDM_DSB_TIER_TRIGGER_TIMESTAMP BIT(1)
#define TPDM_DSB_TIER_PATTERN_TYPE BIT(2)

#define TPDM_CMB_CR_ENABLE BIT(0)
#define TPDM_CMB_CR_TRACE_ON_CHANGE BIT(1)
#define TPDM_CMB_CR_LANE_ENABLE (0xffU<<10)
#define TPDM_CMB_CR_TRIGGER_LANE (7U<<18)
#define TPDM_CMB_TIER_PATTERN_TIMESTAMP BIT(0)
#define TPDM_CMB_TIER_TRIGGER_TIMESTAMP BIT(1)
#define TPDM_CMB_TIER_TIMESTAMP_ALL BIT(2)

#define TPDM_DATASET_DSB BIT(1)
#define TPDM_DATASET_CMB BIT(2)
#define TPDM_DATASET_MCMB BIT(6)
#define TPDM_DATASET_MASK 0x7fU
#define TPDM_DSB_MODE_MASK 0x1ffU
#define TPDM_INTEGRATION_64 0xc00f1409U
#define TPDM_INTEGRATION_32 0xc01f1409U
#define TPDM_INTEGRATION_CYCLES 10U

typedef struct coresight_tpdm_match{
	bool dynamic;
}coresight_tpdm_match;

typedef struct coresight_tpdm{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	coresight_tpdm_dsb_config dsb;
	coresight_tpdm_cmb_config cmb;
	uint32_t datasets;
	uint32_t dsb_element_bits;
	uint32_t cmb_element_bits;
	unsigned dsb_msr_count;
	unsigned cmb_msr_count;
	unsigned enable_refs;
	bool dynamic;
	bool amba_ready;
	bool registered;
	struct coresight_tpdm*next;
}coresight_tpdm;

static spinlock tpdm_registry_lock=spinlock_initiator;
static coresight_tpdm*tpdm_registry;

static const amba_id tpdm_ids[]={
	{.id=0x001f0e00U,.mask=0x00ffff00U},
};

static bool tpdm_has_dsb(const coresight_tpdm*tpdm){
	return tpdm->datasets&TPDM_DATASET_DSB;
}

static bool tpdm_has_cmb(const coresight_tpdm*tpdm){
	return tpdm->datasets&(TPDM_DATASET_CMB|TPDM_DATASET_MCMB);
}

static void tpdm_reset_locked(coresight_tpdm*tpdm){
	memzero(&tpdm->dsb,sizeof(tpdm->dsb));
	memzero(&tpdm->cmb,sizeof(tpdm->cmb));
	tpdm->dsb.trigger_timestamp=true;
}

static void tpdm_program_dsb(coresight_tpdm*tpdm){
	uint32_t value;
	if(!tpdm_has_dsb(tpdm))return;
	for(unsigned index=0;index<CORESIGHT_TPDM_DSB_EDGE_REGS;index++)
		mmio_write32(tpdm->amba.base+TPDM_DSB_EDCR(index),tpdm->dsb.edge_control[index]);
	for(unsigned index=0;index<CORESIGHT_TPDM_DSB_EDGE_MASK_REGS;index++)
		mmio_write32(tpdm->amba.base+TPDM_DSB_EDCMR(index),tpdm->dsb.edge_mask[index]);
	for(unsigned index=0;index<CORESIGHT_TPDM_DSB_PATTERN_REGS;index++){
		mmio_write32(tpdm->amba.base+TPDM_DSB_TPR(index),tpdm->dsb.pattern[index]);
		mmio_write32(tpdm->amba.base+TPDM_DSB_TPMR(index),tpdm->dsb.pattern_mask[index]);
		mmio_write32(tpdm->amba.base+TPDM_DSB_XPR(index),tpdm->dsb.trigger_pattern[index]);
		mmio_write32(tpdm->amba.base+TPDM_DSB_XPMR(index),tpdm->dsb.trigger_pattern_mask[index]);
	}
	for(unsigned index=0;index<tpdm->dsb_msr_count;index++)
		mmio_write32(tpdm->amba.base+TPDM_DSB_MSR(index),tpdm->dsb.msr[index]);
	value=mmio_read32(tpdm->amba.base+TPDM_DSB_TIER);
	value&=~(TPDM_DSB_TIER_PATTERN_TIMESTAMP|
		TPDM_DSB_TIER_TRIGGER_TIMESTAMP|TPDM_DSB_TIER_PATTERN_TYPE);
	if(tpdm->dsb.pattern_timestamp)value|=TPDM_DSB_TIER_PATTERN_TIMESTAMP;
	if(tpdm->dsb.trigger_timestamp)value|=TPDM_DSB_TIER_TRIGGER_TIMESTAMP;
	if(tpdm->dsb.pattern_type)value|=TPDM_DSB_TIER_PATTERN_TYPE;
	mmio_write32(tpdm->amba.base+TPDM_DSB_TIER,value);
	value=mmio_read32(tpdm->amba.base+TPDM_DSB_CR);
	value&=~(TPDM_DSB_CR_PERFORMANCE|TPDM_DSB_CR_HPSEL|
		TPDM_DSB_CR_TEST_MODE|TPDM_DSB_CR_TRIGGER_TYPE);
	value|=(tpdm->dsb.mode&3U)<<9;
	value|=((tpdm->dsb.mode>>4)&0x1fU)<<2;
	if(tpdm->dsb.mode&BIT(3))value|=TPDM_DSB_CR_PERFORMANCE;
	if(tpdm->dsb.trigger_type)value|=TPDM_DSB_CR_TRIGGER_TYPE;
	mmio_write32(tpdm->amba.base+TPDM_DSB_CR,value|TPDM_DSB_CR_ENABLE);
}

static void tpdm_program_cmb(coresight_tpdm*tpdm){
	uint32_t value;
	if(!tpdm_has_cmb(tpdm))return;
	for(unsigned index=0;index<CORESIGHT_TPDM_CMB_PATTERN_REGS;index++){
		mmio_write32(tpdm->amba.base+TPDM_CMB_TPR(index),tpdm->cmb.pattern[index]);
		mmio_write32(tpdm->amba.base+TPDM_CMB_TPMR(index),tpdm->cmb.pattern_mask[index]);
		mmio_write32(tpdm->amba.base+TPDM_CMB_XPR(index),tpdm->cmb.trigger_pattern[index]);
		mmio_write32(tpdm->amba.base+TPDM_CMB_XPMR(index),tpdm->cmb.trigger_pattern_mask[index]);
	}
	for(unsigned index=0;index<tpdm->cmb_msr_count;index++)
		mmio_write32(tpdm->amba.base+TPDM_CMB_MSR(index),tpdm->cmb.msr[index]);
	value=mmio_read32(tpdm->amba.base+TPDM_CMB_TIER);
	value&=~(TPDM_CMB_TIER_PATTERN_TIMESTAMP|
		TPDM_CMB_TIER_TRIGGER_TIMESTAMP|TPDM_CMB_TIER_TIMESTAMP_ALL);
	if(tpdm->cmb.pattern_timestamp)value|=TPDM_CMB_TIER_PATTERN_TIMESTAMP;
	if(tpdm->cmb.trigger_timestamp)value|=TPDM_CMB_TIER_TRIGGER_TIMESTAMP;
	if(tpdm->cmb.timestamp_all)value|=TPDM_CMB_TIER_TIMESTAMP_ALL;
	mmio_write32(tpdm->amba.base+TPDM_CMB_TIER,value);
	value=mmio_read32(tpdm->amba.base+TPDM_CMB_CR);
	value&=~(TPDM_CMB_CR_TRACE_ON_CHANGE|TPDM_CMB_CR_LANE_ENABLE|
		TPDM_CMB_CR_TRIGGER_LANE);
	if(tpdm->cmb.trace_on_change)value|=TPDM_CMB_CR_TRACE_ON_CHANGE;
	if(tpdm->datasets&TPDM_DATASET_MCMB){
		value|=((uint32_t)tpdm->cmb.lane_mask&0xffU)<<10;
		value|=((uint32_t)tpdm->cmb.trigger_lane&7U)<<18;
	}
	mmio_write32(tpdm->amba.base+TPDM_CMB_CR,value|TPDM_CMB_CR_ENABLE);
}

static void tpdm_disable_hw(coresight_tpdm*tpdm){
	uint32_t value;
	coresight_unlock(tpdm->amba.base);
	if(tpdm_has_dsb(tpdm)){
		value=mmio_read32(tpdm->amba.base+TPDM_DSB_CR);
		mmio_write32(tpdm->amba.base+TPDM_DSB_CR,value&~TPDM_DSB_CR_ENABLE);
	}
	if(tpdm_has_cmb(tpdm)){
		value=mmio_read32(tpdm->amba.base+TPDM_CMB_CR);
		mmio_write32(tpdm->amba.base+TPDM_CMB_CR,value&~TPDM_CMB_CR_ENABLE);
	}
	coresight_lock(tpdm->amba.base);
}

static int tpdm_source_enable(coresight_device*csdev){
	coresight_tpdm*tpdm=coresight_get_private(csdev);
	int r=0;
	if(unlikely(!tpdm))return EINVAL;
	spinlock_lock(&tpdm->lock);
	if(tpdm->enable_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(tpdm->enable_refs){
		tpdm->enable_refs++;
		goto done;
	}
	if(tpdm->dynamic){
		if((r=amba_device_power_get(&tpdm->amba))!=0)goto done;
		if((r=coresight_claim_device(tpdm->csdev))!=0){
			(void)amba_device_power_put(&tpdm->amba);
			goto done;
		}
		coresight_unlock(tpdm->amba.base);
		tpdm_program_dsb(tpdm);
		tpdm_program_cmb(tpdm);
		coresight_lock(tpdm->amba.base);
	}
	tpdm->enable_refs=1;
	done:
	spinlock_unlock(&tpdm->lock);
	return r;
}

static int tpdm_source_disable(coresight_device*csdev){
	coresight_tpdm*tpdm=coresight_get_private(csdev);
	if(unlikely(!tpdm))return EINVAL;
	spinlock_lock(&tpdm->lock);
	if(!tpdm->enable_refs){
		spinlock_unlock(&tpdm->lock);
		return EINVAL;
	}
	if(--tpdm->enable_refs==0&&tpdm->dynamic){
		tpdm_disable_hw(tpdm);
		coresight_disclaim_device(tpdm->csdev);
		(void)amba_device_power_put(&tpdm->amba);
	}
	spinlock_unlock(&tpdm->lock);
	return 0;
}

static const coresight_ops tpdm_ops={
	.source_enable=tpdm_source_enable,
	.source_disable=tpdm_source_disable,
};

static coresight_tpdm*tpdm_find_locked(device*dev){
	coresight_tpdm*tpdm;
	for(tpdm=tpdm_registry;tpdm&&tpdm->dev!=dev;tpdm=tpdm->next);
	return tpdm&&tpdm->registered?tpdm:NULL;
}

int coresight_tpdm_element_bits(
	coresight_device*csdev,uint32_t*dsb_bits,uint32_t*cmb_bits
){
	coresight_tpdm*tpdm=coresight_get_private(csdev);
	if(unlikely(!tpdm||tpdm->csdev!=csdev||!tpdm->registered||(!dsb_bits&&!cmb_bits)))return EINVAL;
	spinlock_lock(&tpdm->lock);
	if((tpdm_has_dsb(tpdm)&&!tpdm->dsb_element_bits)||
	(tpdm_has_cmb(tpdm)&&!tpdm->cmb_element_bits)||
	(!tpdm->dsb_element_bits&&!tpdm->cmb_element_bits)){
		spinlock_unlock(&tpdm->lock);
		return ENODATA;
	}
	if(dsb_bits)*dsb_bits=tpdm->dsb_element_bits;
	if(cmb_bits)*cmb_bits=tpdm->cmb_element_bits;
	spinlock_unlock(&tpdm->lock);
	return 0;
}

int coresight_tpdm_configure_dsb(
	device*dev,const coresight_tpdm_dsb_config*config
){
	coresight_tpdm*tpdm;
	int r=0;
	if(unlikely(!dev||!config||config->mode&~TPDM_DSB_MODE_MASK))return EINVAL;
	spinlock_lock(&tpdm_registry_lock);
	if(!(tpdm=tpdm_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpdm->lock);
		if(!tpdm->dynamic||!tpdm_has_dsb(tpdm))r=EOPNOTSUPP;
		else if(tpdm->enable_refs)r=EBUSY;
		else memcpy(&tpdm->dsb,config,sizeof(tpdm->dsb));
		spinlock_unlock(&tpdm->lock);
	}
	spinlock_unlock(&tpdm_registry_lock);
	return r;
}

int coresight_tpdm_configure_cmb(
	device*dev,const coresight_tpdm_cmb_config*config
){
	coresight_tpdm*tpdm;
	int r=0;
	if(unlikely(!dev||!config||config->trigger_lane>=8U))return EINVAL;
	spinlock_lock(&tpdm_registry_lock);
	if(!(tpdm=tpdm_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpdm->lock);
		if(!tpdm->dynamic||!tpdm_has_cmb(tpdm))r=EOPNOTSUPP;
		else if(tpdm->enable_refs)r=EBUSY;
		else memcpy(&tpdm->cmb,config,sizeof(tpdm->cmb));
		spinlock_unlock(&tpdm->lock);
	}
	spinlock_unlock(&tpdm_registry_lock);
	return r;
}

int coresight_tpdm_reset(device*dev){
	coresight_tpdm*tpdm;
	int r=0;
	if(unlikely(!dev))return EINVAL;
	spinlock_lock(&tpdm_registry_lock);
	if(!(tpdm=tpdm_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpdm->lock);
		if(!tpdm->dynamic)r=EOPNOTSUPP;
		else if(tpdm->enable_refs)r=EBUSY;
		else tpdm_reset_locked(tpdm);
		spinlock_unlock(&tpdm->lock);
	}
	spinlock_unlock(&tpdm_registry_lock);
	return r;
}

int coresight_tpdm_integration_test(device*dev,unsigned width_bits){
	coresight_tpdm*tpdm;
	uint32_t value;
	int r=0;
	if(unlikely(!dev||(width_bits!=32U&&width_bits!=64U)))return EINVAL;
	value=width_bits==64U?TPDM_INTEGRATION_64:TPDM_INTEGRATION_32;
	spinlock_lock(&tpdm_registry_lock);
	if(!(tpdm=tpdm_find_locked(dev)))r=ENOENT;
	else{
		spinlock_lock(&tpdm->lock);
		if(!tpdm->dynamic)r=EOPNOTSUPP;
		else if(!tpdm->enable_refs)r=EACCES;
		else{
			coresight_unlock(tpdm->amba.base);
			mmio_write32(tpdm->amba.base+TPDM_ITCNTRL,1);
			for(unsigned index=0;index<TPDM_INTEGRATION_CYCLES;index++)
				mmio_write32(tpdm->amba.base+TPDM_ITATBCNTRL,value);
			mmio_write32(tpdm->amba.base+TPDM_ITCNTRL,0);
			coresight_lock(tpdm->amba.base);
		}
		spinlock_unlock(&tpdm->lock);
	}
	spinlock_unlock(&tpdm_registry_lock);
	return r;
}

static int tpdm_read_properties(coresight_tpdm*tpdm){
	uint32_t value;
	int r;
	if(of_read_u32(&tpdm->dev->of,"qcom,dsb-element-bits",&value)==0){
		if(!tpdm_has_dsb(tpdm)||(value!=32U&&value!=64U))return EINVAL;
		tpdm->dsb_element_bits=value;
	}
	if(of_read_u32(&tpdm->dev->of,"qcom,cmb-element-bits",&value)==0){
		if(!tpdm_has_cmb(tpdm)||(value!=8U&&value!=32U&&value!=64U))
			return EINVAL;
		tpdm->cmb_element_bits=value;
	}
	r=of_read_u32(&tpdm->dev->of,"qcom,dsb-msrs-num",&value);
	if(!r){
		if(!tpdm_has_dsb(tpdm)||value>CORESIGHT_TPDM_MSR_REGS)return EINVAL;
		tpdm->dsb_msr_count=value;
	}
	r=of_read_u32(&tpdm->dev->of,"qcom,cmb-msrs-num",&value);
	if(!r){
		if(!tpdm_has_cmb(tpdm)||value>CORESIGHT_TPDM_MSR_REGS)return EINVAL;
		tpdm->cmb_msr_count=value;
	}
	return 0;
}

static int tpdm_probe(device*dev){
	const coresight_tpdm_match*match;
	coresight_tpdm*tpdm;
	coresight_desc desc;
	int r;
	if(unlikely(!dev||!(tpdm=dev->data)||!dev->of.match))return EINVAL;
	match=dev->of.match->data;
	if(unlikely(!match))return EINVAL;
	memzero(tpdm,sizeof(*tpdm));
	tpdm->dev=dev,tpdm->dynamic=match->dynamic;
	spinlock_init(&tpdm->lock);
	if(tpdm->dynamic){
		if((r=amba_device_init(&tpdm->amba,dev,tpdm_ids,ARRAY_SIZE(tpdm_ids)))!=0)return r;
		tpdm->amba_ready=true;
		tpdm->datasets=tpdm->amba.periphid&TPDM_DATASET_MASK;
	}else{
		if(of_count_u32(&dev->of,"qcom,dsb-element-bits")>0)
			tpdm->datasets|=TPDM_DATASET_DSB;
		if(of_count_u32(&dev->of,"qcom,cmb-element-bits")>0)
			tpdm->datasets|=TPDM_DATASET_CMB;
	}
	/* A static TPDM is programmed by its subsystem and may name no dataset: it is only a trace source. */
	if(!tpdm->datasets&&tpdm->dynamic){
		r=ENODEV;
		goto fail;
	}
	if((r=tpdm_read_properties(tpdm))!=0)goto fail;
	tpdm_reset_locked(tpdm);
	desc=(coresight_desc){
		.dev=dev,
		.amba=tpdm->dynamic?&tpdm->amba:NULL,
		.type=CORESIGHT_DEV_SOURCE,
		.ops=&tpdm_ops,
		.private=tpdm,
	};
	if(!(tpdm->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(tpdm->dynamic){
		coresight_disclaim_device(tpdm->csdev);
		(void)amba_device_power_put(&tpdm->amba);
	}
	spinlock_lock(&tpdm_registry_lock);
	tpdm->registered=true,tpdm->next=tpdm_registry,tpdm_registry=tpdm;
	spinlock_unlock(&tpdm_registry_lock);
	dev_verb(dev,"TPDM datasets %#x, DSB %u-bit, CMB %u-bit",tpdm->datasets,tpdm->dsb_element_bits,tpdm->cmb_element_bits);
	return 0;

	fail:
	if(tpdm->csdev){
		(void)coresight_unregister(tpdm->csdev);
		tpdm->csdev=NULL;
	}
	if(tpdm->amba_ready){
		(void)amba_device_cleanup(&tpdm->amba);
		tpdm->amba_ready=false;
	}
	return r;
}

static int tpdm_remove(device*dev){
	coresight_tpdm*tpdm=dev?dev->data:NULL;
	coresight_tpdm**at;
	int r;
	if(unlikely(!tpdm))return EINVAL;
	if(tpdm->csdev){
		if((r=coresight_unregister(tpdm->csdev))!=0)return r;
		tpdm->csdev=NULL;
	}
	spinlock_lock(&tpdm_registry_lock);
	for(at=&tpdm_registry;*at&&*at!=tpdm;at=&(*at)->next);
	if(*at)*at=tpdm->next;
	tpdm->registered=false,tpdm->next=NULL;
	spinlock_unlock(&tpdm_registry_lock);
	if(tpdm->amba_ready){
		if((r=amba_device_cleanup(&tpdm->amba))!=0)return r;
		tpdm->amba_ready=false;
	}
	return 0;
}

static const coresight_tpdm_match tpdm_dynamic={.dynamic=true};
static const coresight_tpdm_match tpdm_static={.dynamic=false};
static of_match tpdm_matches[]={
	{.compatible="qcom,coresight-tpdm",.data=&tpdm_dynamic},
	{.compatible="qcom,coresight-static-tpdm",.data=&tpdm_static},
	{NULL,NULL},
};

static driver coresight_tpdm_driver={
	.id="coresight-tpdm",
	.name="Qualcomm CoreSight TPDM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_tpdm),
	.of=tpdm_matches,
	.probe=tpdm_probe,
	.remove=tpdm_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_tpdm_driver);
