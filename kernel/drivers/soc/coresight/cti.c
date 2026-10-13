/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-cti"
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

#define CTICONTROL 0x000U
#define CTIAPPSET 0x014U
#define CTIAPPCLEAR 0x018U
#define CTIAPPPULSE 0x01cU
#define CTIINEN(n) (0x020U+4U*(n))
#define CTIOUTEN(n) (0x0a0U+4U*(n))
#define CTIGATE 0x140U
#define CTIDEVID 0xfc8U
#define CTI_MAX_TRIGGERS 32U
#define CTI_MAX_CHANNELS 32U
#define CTI_DEVARCH 0x47701a14U
#define CTI_DEVARCH_MASK 0xfff0ffffU
#define CTI_DEVTYPE 0x14U

struct coresight_cti{
	device*dev;
	amba_device amba;
	spinlock lock;
	uint32_t input_enable[CTI_MAX_TRIGGERS];
	uint32_t output_enable[CTI_MAX_TRIGGERS];
	uint32_t gate_mask;
	uint32_t application_set;
	unsigned trigger_count;
	unsigned channel_count;
	unsigned enable_refs;
	unsigned users;
	bool amba_ready;
	bool registered;
	coresight_cti*next;
};

static spinlock cti_registry_lock=spinlock_initiator;
static coresight_cti*cti_registry;

#define CTI_UCI_ID(_id) \
	{\
		.id=(_id),\
		.mask=0x000fffffU,\
		.devarch=CTI_DEVARCH,\
		.devarch_mask=CTI_DEVARCH_MASK,\
		.devtype=CTI_DEVTYPE,\
	}

static const amba_id cti_ids[]={
	{.id=0x000bb906U,.mask=0x000fffffU},
	{.id=0x000bb922U,.mask=0x000fffffU},
	{.id=0x000bb9a8U,.mask=0x000fffffU},
	{.id=0x000bb9aaU,.mask=0x000fffffU},
	CTI_UCI_ID(0x000bb9daU),
	CTI_UCI_ID(0x000bb9edU),
};

static void cti_write_configuration(coresight_cti*cti){
	uint32_t channel_mask=cti->channel_count==32?UINT32_MAX:
		(uint32_t)(BIT(cti->channel_count)-1U);
	coresight_unlock(cti->amba.base);
	mmio_write32(cti->amba.base+CTICONTROL,0);
	for(unsigned trigger=0;trigger<cti->trigger_count;trigger++){
		mmio_write32(cti->amba.base+CTIINEN(trigger),cti->input_enable[trigger]);
		mmio_write32(cti->amba.base+CTIOUTEN(trigger),cti->output_enable[trigger]);
	}
	mmio_write32(cti->amba.base+CTIGATE,cti->gate_mask);
	mmio_write32(cti->amba.base+CTIAPPCLEAR,channel_mask);
	mmio_write32(cti->amba.base+CTIAPPSET,cti->application_set);
	mmio_write32(cti->amba.base+CTICONTROL,1);
	coresight_lock(cti->amba.base);
}

coresight_cti*coresight_cti_get(device*dev){
	coresight_cti*cti;
	int error=ENOENT;
	if(unlikely(!dev)){
		SETERR(EINVAL);
		return NULL;
	}
	spinlock_lock(&cti_registry_lock);
	for(cti=cti_registry;cti&&cti->dev!=dev;cti=cti->next);
	if(cti&&cti->registered){
		if(cti->users==UINT_MAX)cti=NULL,error=EOVERFLOW;
		else cti->users++,error=0;
	}else cti=NULL;
	spinlock_unlock(&cti_registry_lock);
	if(!cti)SETERR(error);
	return cti;
}

void coresight_cti_put(coresight_cti*cti){
	if(!cti)return;
	spinlock_lock(&cti_registry_lock);
	if(cti->users)cti->users--;
	spinlock_unlock(&cti_registry_lock);
}

int coresight_cti_enable(coresight_cti*cti){
	int r=0;
	if(unlikely(!cti||!cti->registered))return EINVAL;
	spinlock_lock(&cti->lock);
	if(cti->enable_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(cti->enable_refs++==0){
		if((r=amba_device_power_get(&cti->amba))!=0)
			cti->enable_refs--;
		else if((r=coresight_claim(cti->amba.base))!=0){
			(void)amba_device_power_put(&cti->amba);
			cti->enable_refs--;
		}else cti_write_configuration(cti);
	}
	done:
	spinlock_unlock(&cti->lock);
	return r;
}

int coresight_cti_disable(coresight_cti*cti){
	if(unlikely(!cti||!cti->registered))return EINVAL;
	spinlock_lock(&cti->lock);
	if(!cti->enable_refs){
		spinlock_unlock(&cti->lock);
		return EINVAL;
	}
	if(--cti->enable_refs==0){
		coresight_unlock(cti->amba.base);
		mmio_write32(cti->amba.base+CTICONTROL,0);
		coresight_lock(cti->amba.base);
		coresight_disclaim(cti->amba.base);
		(void)amba_device_power_put(&cti->amba);
	}
	spinlock_unlock(&cti->lock);
	return 0;
}

static int cti_trigger_op(
	coresight_cti*cti,bool output,unsigned trigger,unsigned channel,bool attach
){
	uint32_t*values,value;
	unsigned offset;
	if(unlikely(!cti||!cti->registered||trigger>=cti->trigger_count||channel>=cti->channel_count))return EINVAL;
	spinlock_lock(&cti->lock);
	values=output?cti->output_enable:cti->input_enable;
	if(attach)values[trigger]|=(uint32_t)BIT(channel);
	else values[trigger]&=~(uint32_t)BIT(channel);
	value=values[trigger];
	if(cti->enable_refs){
		offset=output?CTIOUTEN(trigger):CTIINEN(trigger);
		coresight_unlock(cti->amba.base);
		mmio_write32(cti->amba.base+offset,value);
		coresight_lock(cti->amba.base);
	}
	spinlock_unlock(&cti->lock);
	return 0;
}

int coresight_cti_map_trigger(
	coresight_cti*cti,bool output,unsigned trigger,unsigned channel
){
	return cti_trigger_op(cti,output,trigger,channel,true);
}

int coresight_cti_unmap_trigger(
	coresight_cti*cti,bool output,unsigned trigger,unsigned channel
){
	return cti_trigger_op(cti,output,trigger,channel,false);
}

int coresight_cti_gate(coresight_cti*cti,unsigned channel,bool gate){
	if(unlikely(!cti||!cti->registered||channel>=cti->channel_count))
		return EINVAL;
	spinlock_lock(&cti->lock);
	if(gate)cti->gate_mask&=~(uint32_t)BIT(channel);
	else cti->gate_mask|=(uint32_t)BIT(channel);
	if(cti->enable_refs){
		coresight_unlock(cti->amba.base);
		mmio_write32(cti->amba.base+CTIGATE,cti->gate_mask);
		coresight_lock(cti->amba.base);
	}
	spinlock_unlock(&cti->lock);
	return 0;
}

static int cti_application_op(
	coresight_cti*cti,unsigned channel,unsigned operation
){
	uint32_t bit,offset,value;
	if(unlikely(!cti||!cti->registered||channel>=cti->channel_count||operation>2U))return EINVAL;
	bit=(uint32_t)BIT(channel);
	spinlock_lock(&cti->lock);
	if(operation==0){
		cti->application_set|=bit,offset=CTIAPPSET;
		value=cti->application_set;
	}else if(operation==1){
		cti->application_set&=~bit,offset=CTIAPPCLEAR,value=bit;
	}else{
		cti->application_set&=~bit,offset=CTIAPPPULSE,value=bit;
	}
	if(cti->enable_refs){
		coresight_unlock(cti->amba.base);
		mmio_write32(cti->amba.base+offset,value);
		coresight_lock(cti->amba.base);
	}
	spinlock_unlock(&cti->lock);
	return 0;
}

int coresight_cti_set(coresight_cti*cti,unsigned channel){
	return cti_application_op(cti,channel,0);
}
int coresight_cti_clear(coresight_cti*cti,unsigned channel){
	return cti_application_op(cti,channel,1);
}
int coresight_cti_pulse(coresight_cti*cti,unsigned channel){
	return cti_application_op(cti,channel,2);
}

static int cti_probe(device*dev){
	coresight_cti*cti;
	uint32_t devid;
	int r;
	if(unlikely(!dev||!(cti=dev->data)))return EINVAL;
	memzero(cti,sizeof(*cti));
	cti->dev=dev;
	spinlock_init(&cti->lock);
	if((r=amba_device_init(&cti->amba,dev,cti_ids,ARRAY_SIZE(cti_ids)))!=0)return r;
	cti->amba_ready=true;
	coresight_disclaim(cti->amba.base);
	devid=mmio_read32(cti->amba.base+CTIDEVID);
	cti->trigger_count=(devid>>8)&0xffU;
	cti->channel_count=(devid>>16)&0xfU;
	if(!cti->trigger_count)cti->trigger_count=8;
	if(!cti->channel_count)cti->channel_count=4;
	cti->trigger_count=MIN(cti->trigger_count,CTI_MAX_TRIGGERS);
	cti->channel_count=MIN(cti->channel_count,CTI_MAX_CHANNELS);
	cti->gate_mask=cti->channel_count==32?UINT32_MAX:
		(uint32_t)(BIT(cti->channel_count)-1U);
	amba_device_power_put(&cti->amba);
	spinlock_lock(&cti_registry_lock);
	for(coresight_cti*iterator=cti_registry;iterator;iterator=iterator->next)
		if(iterator->dev==dev){
			spinlock_unlock(&cti_registry_lock);
			r=EEXIST;
			goto fail;
		}
	cti->registered=true,cti->next=cti_registry,cti_registry=cti;
	spinlock_unlock(&cti_registry_lock);
	dev_info(dev,"CTI with %u triggers and %u channels",cti->trigger_count,cti->channel_count);
	return 0;

	fail:
	if(cti->amba_ready){
		(void)amba_device_cleanup(&cti->amba);
		cti->amba_ready=false;
	}
	return r;
}

static int cti_remove(device*dev){
	coresight_cti*cti=dev?dev->data:NULL;
	coresight_cti**at;
	int r;
	if(unlikely(!cti))return EINVAL;
	spinlock_lock(&cti_registry_lock);
	spinlock_lock(&cti->lock);
	if(cti->users||cti->enable_refs){
		spinlock_unlock(&cti->lock);
		spinlock_unlock(&cti_registry_lock);
		return EBUSY;
	}
	for(at=&cti_registry;*at&&*at!=cti;at=&(*at)->next);
	if(!*at||!cti->registered){
		spinlock_unlock(&cti->lock);
		spinlock_unlock(&cti_registry_lock);
		return ENOENT;
	}
	*at=cti->next;
	cti->registered=false,cti->next=NULL;
	spinlock_unlock(&cti->lock);
	spinlock_unlock(&cti_registry_lock);
	if(cti->amba_ready){
		if((r=amba_device_cleanup(&cti->amba))!=0){
			spinlock_lock(&cti_registry_lock);
			cti->registered=true,cti->next=cti_registry;
			cti_registry=cti;
			spinlock_unlock(&cti_registry_lock);
			return r;
		}
		cti->amba_ready=false;
	}
	return 0;
}

static of_match cti_matches[]={
	{.compatible="arm,coresight-cti-v8-arch"},
	{.compatible="arm,coresight-cti"},
	{NULL,NULL},
};

static driver coresight_cti_driver={
	.id="coresight-cti",
	.name="Arm CoreSight cross trigger interface",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_cti),
	.of=cti_matches,
	.probe=cti_probe,
	.remove=cti_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_cti_driver);
