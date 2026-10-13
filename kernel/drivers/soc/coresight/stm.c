/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-stm"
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

#define STMHEER 0xd00U
#define STMHETER 0xd20U
#define STMHEBSR 0xd60U
#define STMHEMCR 0xd64U
#define STMSPER 0xe00U
#define STMSPSCR 0xe60U
#define STMSPTRIGCSR 0xe70U
#define STMTCSR 0xe80U
#define STMSYNCR 0xe90U
#define STMSPFEAT2R 0xea4U
#define STMDEVID 0xfc8U

#define STM_CHANNEL_BYTES 256U
#define STM_PACKET_DATA 0x98U
#define STM_FLAG_GUARANTEED BIT(7)
#define STM_TCSR_BUSY BIT(23)
#define STM_DEFAULT_CHANNELS 32U
#define STM_MAX_CHANNELS 0x1ffffU

typedef struct coresight_stm{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	uint8_t*stimulus;
	size_t stimulus_size;
	unsigned channel_count;
	unsigned write_bytes;
	unsigned trace_id;
	unsigned enable_refs;
	bool amba_ready;
	bool trace_id_ready;
	bool registered;
	struct coresight_stm*next;
}coresight_stm;

static spinlock stm_registry_lock=spinlock_initiator;
static coresight_stm*stm_registry;

static const amba_id stm_ids[]={
	{.id=0x000bb962U,.mask=0x000fffffU},
	{.id=0x000bb963U,.mask=0x000fffffU},
};

static int stm_source_enable(coresight_device*csdev){
	coresight_stm*stm=coresight_get_private(csdev);
	int r=0;
	if(unlikely(!stm))return EINVAL;
	spinlock_lock(&stm->lock);
	if(stm->enable_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(stm->enable_refs++==0){
		if((r=amba_device_power_get(&stm->amba))!=0){
			stm->enable_refs--;
			goto done;
		}
		if((r=coresight_claim_device(stm->csdev))!=0){
			(void)amba_device_power_put(&stm->amba);
			stm->enable_refs--;
			goto done;
		}
		coresight_unlock(stm->amba.base);
		mmio_write32(stm->amba.base+STMSPTRIGCSR,0x10U);
		mmio_write32(stm->amba.base+STMSPSCR,0);
		mmio_write32(stm->amba.base+STMSPER,UINT32_MAX);
		mmio_write32(stm->amba.base+STMSYNCR,0xfffU);
		mmio_write32(stm->amba.base+STMTCSR,(stm->trace_id<<16)|BIT(1)|BIT(0));
		coresight_lock(stm->amba.base);
	}
	done:
	spinlock_unlock(&stm->lock);
	return r;
}

static int stm_source_disable(coresight_device*csdev){
	coresight_stm*stm=coresight_get_private(csdev);
	uint32_t value;
	if(unlikely(!stm))return EINVAL;
	spinlock_lock(&stm->lock);
	if(!stm->enable_refs){
		spinlock_unlock(&stm->lock);
		return EINVAL;
	}
	if(--stm->enable_refs==0){
		coresight_unlock(stm->amba.base);
		value=mmio_read32(stm->amba.base+STMTCSR)&~BIT(0);
		mmio_write32(stm->amba.base+STMTCSR,value);
		mmio_write32(stm->amba.base+STMSPER,0);
		mmio_write32(stm->amba.base+STMSPTRIGCSR,0);
		mmio_write32(stm->amba.base+STMHEMCR,0);
		mmio_write32(stm->amba.base+STMHEER,0);
		mmio_write32(stm->amba.base+STMHETER,0);
		coresight_lock(stm->amba.base);
		if(coresight_wait_bits(stm->amba.base,STMTCSR,STM_TCSR_BUSY,0)!=0)dev_warn(stm->dev,"STM stop timed out");
		coresight_disclaim_device(stm->csdev);
		(void)amba_device_power_put(&stm->amba);
	}
	spinlock_unlock(&stm->lock);
	return 0;
}

static const coresight_ops stm_ops={
	.source_enable=stm_source_enable,
	.source_disable=stm_source_disable,
};

static void stm_send(uint8_t*address,const uint8_t*data,size_t size){
	uint64_t aligned=0;
	memcpy(&aligned,data,size);
	switch(size){
		case 8:mmio_write64(address,aligned);break;
		case 4:mmio_write32(address,(uint32_t)aligned);break;
		case 2:mmio_write16(address,(uint16_t)aligned);break;
		default:mmio_write8(address,(uint8_t)aligned);break;
	}
}

size_t coresight_stm_write(
	device*dev,unsigned channel,const void*buffer,size_t length,bool guaranteed
){
	coresight_stm*stm;
	const uint8_t*input=buffer;
	uint8_t*address;
	size_t done=0,chunk;
	if(unlikely(!dev||(!buffer&&length))){
		SETERR(EINVAL);
		return 0;
	}
	spinlock_lock(&stm_registry_lock);
	for(stm=stm_registry;stm&&stm->dev!=dev;stm=stm->next);
	if(!stm||!stm->registered){
		spinlock_unlock(&stm_registry_lock);
		SETERR(ENOENT);
		return 0;
	}
	spinlock_lock(&stm->lock);
	if(!stm->enable_refs||channel>=stm->channel_count){
		spinlock_unlock(&stm->lock);
		spinlock_unlock(&stm_registry_lock);
		SETERR(!stm->enable_refs?EACCES:ERANGE);
		return 0;
	}
	address=stm->stimulus+channel*STM_CHANNEL_BYTES+
		(STM_PACKET_DATA&~(guaranteed?STM_FLAG_GUARANTEED:0U));
	while(done<length){
		chunk=MIN((size_t)stm->write_bytes,length-done);
		if(chunk>=8&&stm->write_bytes>=8)chunk=8;
		else if(chunk>=4)chunk=4;
		else if(chunk>=2)chunk=2;
		else chunk=1;
		stm_send(address,input+done,chunk);
		done+=chunk;
	}
	spinlock_unlock(&stm->lock);
	spinlock_unlock(&stm_registry_lock);
	return done;
}

static device_mem*stm_stimulus_resource(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem*resource=dev->res;
	int index;
	if(!tree)return NULL;
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names","stm-stimulus-base");
	if(index<0)return NULL;
	while(resource&&index-->0)resource=resource->next;
	return resource;
}

static int stm_probe(device*dev){
	coresight_stm*stm;
	coresight_desc desc;
	device_mem*stimulus;
	uint32_t devid,feature;
	int trace_id,r;
	if(unlikely(!dev||!(stm=dev->data)))return EINVAL;
	memzero(stm,sizeof(*stm));
	stm->dev=dev;
	spinlock_init(&stm->lock);
	if((r=amba_device_init(&stm->amba,dev,stm_ids,ARRAY_SIZE(stm_ids)))!=0)return r;
	stm->amba_ready=true;
	coresight_disclaim(stm->amba.base);
	if(!(stimulus=stm_stimulus_resource(dev))||!stimulus->base||
	stimulus->base>(uint64_t)(uintptr_t)-1||
	stimulus->length<STM_CHANNEL_BYTES){
		r=ENODEV;
		goto fail;
	}
	stm->stimulus=(uint8_t*)(uintptr_t)stimulus->base;
	stm->stimulus_size=(size_t)MIN(stimulus->length,(uint64_t)SIZE_MAX);
	devid=mmio_read32(stm->amba.base+STMDEVID)&STM_MAX_CHANNELS;
	stm->channel_count=devid?:STM_DEFAULT_CHANNELS;
	stm->channel_count=MIN(stm->channel_count,(unsigned)(stm->stimulus_size/STM_CHANNEL_BYTES));
	if(!stm->channel_count){
		r=EINVAL;
		goto fail;
	}
	feature=mmio_read32(stm->amba.base+STMSPFEAT2R);
	stm->write_bytes=((feature>>12)&0xfU)?8U:4U;
	trace_id=coresight_trace_id_get();
	if(trace_id<0){
		r=-trace_id;
		goto fail;
	}
	stm->trace_id=(unsigned)trace_id,stm->trace_id_ready=true;
	desc=(coresight_desc){
		.dev=dev,
		.amba=&stm->amba,
		.type=CORESIGHT_DEV_SOURCE,
		.ops=&stm_ops,
		.private=stm,
	};
	if(!(stm->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	amba_device_power_put(&stm->amba);
	spinlock_lock(&stm_registry_lock);
	stm->registered=true,stm->next=stm_registry,stm_registry=stm;
	spinlock_unlock(&stm_registry_lock);
	dev_info(dev,"STM with %u stimulus channels, trace ID %#x",stm->channel_count,stm->trace_id);
	return 0;

	fail:
	if(stm->trace_id_ready){
		coresight_trace_id_put(stm->trace_id);
		stm->trace_id_ready=false;
	}
	if(stm->amba_ready){
		(void)amba_device_cleanup(&stm->amba);
		stm->amba_ready=false;
	}
	return r;
}

static int stm_remove(device*dev){
	coresight_stm*stm=dev?dev->data:NULL;
	coresight_stm**at;
	int r;
	if(unlikely(!stm))return EINVAL;
	if(stm->csdev){
		if((r=coresight_unregister(stm->csdev))!=0)return r;
		stm->csdev=NULL;
	}
	spinlock_lock(&stm_registry_lock);
	for(at=&stm_registry;*at&&*at!=stm;at=&(*at)->next);
	if(*at)*at=stm->next;
	stm->registered=false,stm->next=NULL;
	spinlock_unlock(&stm_registry_lock);
	if(stm->amba_ready){
		if((r=amba_device_cleanup(&stm->amba))!=0)return r;
		stm->amba_ready=false;
	}
	if(stm->trace_id_ready){
		coresight_trace_id_put(stm->trace_id);
		stm->trace_id_ready=false;
	}
	return 0;
}

static of_match stm_matches[]={
	{.compatible="arm,coresight-stm"},
	{NULL,NULL},
};

static driver coresight_stm_driver={
	.id="coresight-stm",
	.name="Arm CoreSight system trace macrocell",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_stm),
	.of=stm_matches,
	.probe=stm_probe,
	.remove=stm_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_stm_driver);
