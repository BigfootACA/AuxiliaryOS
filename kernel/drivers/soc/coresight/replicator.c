/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-replicator"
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

#define REPLICATOR_IDFILTER0 0x000U
#define REPLICATOR_IDFILTER1 0x004U
#define REPLICATOR_PORTS 2U

typedef struct coresight_replicator_match{
	bool dynamic;
}coresight_replicator_match;

typedef struct coresight_replicator{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	unsigned refs[REPLICATOR_PORTS];
	unsigned active_ports;
	bool loses_context;
	bool dynamic;
	bool amba_ready;
}coresight_replicator;

static const amba_id replicator_ids[]={
	{.id=0x000bb909U,.mask=0x000fffffU},
	{.id=0x000bb9ecU,.mask=0x000fffffU},
};

static void replicator_reset(coresight_replicator*replicator){
	coresight_unlock(replicator->amba.base);
	mmio_write32(replicator->amba.base+REPLICATOR_IDFILTER0,0xffU);
	mmio_write32(replicator->amba.base+REPLICATOR_IDFILTER1,0xffU);
	coresight_lock(replicator->amba.base);
}

static int replicator_enable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_replicator*replicator=coresight_get_private(csdev);
	uint32_t id0,id1;
	int r=0;
	(void)in_port;
	if(unlikely(!replicator||out_port>=REPLICATOR_PORTS))return EINVAL;
	spinlock_lock(&replicator->lock);
	if(replicator->refs[out_port]==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(replicator->refs[out_port]++==0){
		if(replicator->dynamic&&replicator->active_ports==0&&
		(r=amba_device_power_get(&replicator->amba))!=0){
			replicator->refs[out_port]--;
			goto done;
		}
		if(replicator->dynamic&&replicator->active_ports==0&&
		(r=coresight_claim_device(replicator->csdev))!=0){
			(void)amba_device_power_put(&replicator->amba);
			replicator->refs[out_port]--;
			goto done;
		}
		if(replicator->dynamic){
			coresight_unlock(replicator->amba.base);
			id0=mmio_read32(replicator->amba.base+REPLICATOR_IDFILTER0);
			id1=mmio_read32(replicator->amba.base+REPLICATOR_IDFILTER1);
			if(replicator->loses_context&&!id0&&!id1)id0=id1=0xffU;
			if(out_port==0)id0=0;else id1=0;
			mmio_write32(replicator->amba.base+REPLICATOR_IDFILTER0,id0);
			mmio_write32(replicator->amba.base+REPLICATOR_IDFILTER1,id1);
			coresight_lock(replicator->amba.base);
		}
		replicator->active_ports++;
	}
	done:
	spinlock_unlock(&replicator->lock);
	return r;
}

static int replicator_disable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_replicator*replicator=coresight_get_private(csdev);
	(void)in_port;
	if(unlikely(!replicator||out_port>=REPLICATOR_PORTS))return EINVAL;
	spinlock_lock(&replicator->lock);
	if(unlikely(!replicator->refs[out_port])){
		spinlock_unlock(&replicator->lock);
		return EINVAL;
	}
	if(--replicator->refs[out_port]==0){
		if(replicator->dynamic){
			coresight_unlock(replicator->amba.base);
			mmio_write32(replicator->amba.base+(out_port?
				REPLICATOR_IDFILTER1:REPLICATOR_IDFILTER0),0xffU);
			coresight_lock(replicator->amba.base);
		}
		replicator->active_ports--;
		if(replicator->dynamic&&!replicator->active_ports){
			coresight_disclaim_device(replicator->csdev);
			(void)amba_device_power_put(&replicator->amba);
		}
	}
	spinlock_unlock(&replicator->lock);
	return 0;
}

static const coresight_ops replicator_ops={
	.link_enable=replicator_enable,
	.link_disable=replicator_disable,
};

static int replicator_probe(device*dev){
	const coresight_replicator_match*match;
	coresight_replicator*replicator;
	coresight_desc desc;
	fdt tree;
	int r;
	if(unlikely(!dev||!(replicator=dev->data)||!dev->of.match||
	!(match=dev->of.match->data)))return EINVAL;
	memzero(replicator,sizeof(*replicator));
	replicator->dev=dev,replicator->dynamic=match->dynamic;
	spinlock_init(&replicator->lock);
	tree=of_node_get_fdt(&dev->of);
	replicator->loses_context=tree&&fdt_getprop(tree,dev->of.node,"qcom,replicator-loses-context",NULL);
	if(replicator->dynamic){
		if((r=amba_device_init(&replicator->amba,dev,replicator_ids,ARRAY_SIZE(replicator_ids)))!=0)return r;
		replicator->amba_ready=true;
		coresight_disclaim(replicator->amba.base);
		if((r=coresight_claim(replicator->amba.base))!=0)goto fail;
		replicator_reset(replicator);
		coresight_disclaim(replicator->amba.base);
	}
	desc=(coresight_desc){
		.dev=dev,
		.amba=match->dynamic?&replicator->amba:NULL,
		.type=CORESIGHT_DEV_LINK,
		.ops=&replicator_ops,
		.private=replicator,
	};
	if(!(replicator->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(replicator->dynamic)amba_device_power_put(&replicator->amba);
	return 0;

	fail:
	if(replicator->amba_ready){
		(void)amba_device_cleanup(&replicator->amba);
		replicator->amba_ready=false;
	}
	return r;
}

static int replicator_remove(device*dev){
	coresight_replicator*replicator=dev?dev->data:NULL;
	int r;
	if(unlikely(!replicator))return EINVAL;
	if(replicator->csdev){
		if((r=coresight_unregister(replicator->csdev))!=0)return r;
		replicator->csdev=NULL;
	}
	if(replicator->amba_ready){
		if((r=amba_device_cleanup(&replicator->amba))!=0)return r;
		replicator->amba_ready=false;
	}
	return 0;
}

static const coresight_replicator_match replicator_dynamic={.dynamic=true};
static const coresight_replicator_match replicator_static={.dynamic=false};
static of_match replicator_matches[]={
	{.compatible="arm,coresight-dynamic-replicator",.data=&replicator_dynamic},
	{.compatible="arm,coresight-replicator",.data=&replicator_static},
	{.compatible="arm,coresight-static-replicator",.data=&replicator_static},
	{NULL,NULL},
};

static driver coresight_replicator_driver={
	.id="coresight-replicator",
	.name="Arm CoreSight replicator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_replicator),
	.of=replicator_matches,
	.probe=replicator_probe,
	.remove=replicator_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_replicator_driver);
