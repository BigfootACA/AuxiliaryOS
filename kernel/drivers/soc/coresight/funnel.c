/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "coresight-funnel"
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

#define FUNNEL_FUNCTL 0x000U
#define FUNNEL_PRICTL 0x004U
#define FUNNEL_HOLDTIME_MASK 0xf00U
#define FUNNEL_HOLDTIME (0x7U<<8)
#define FUNNEL_PORTS 8U

typedef struct coresight_funnel_match{
	bool dynamic;
}coresight_funnel_match;

typedef struct coresight_funnel{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	spinlock lock;
	uint32_t priority;
	unsigned refs[FUNNEL_PORTS];
	unsigned active_ports;
	bool dynamic;
	bool amba_ready;
}coresight_funnel;

static const amba_id funnel_ids[]={
	{.id=0x000bb908U,.mask=0x000fffffU},
	{.id=0x000bb9ebU,.mask=0x000fffffU},
};

static int funnel_enable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_funnel*funnel=coresight_get_private(csdev);
	uint32_t value;
	int r=0;
	(void)out_port;
	if(unlikely(!funnel||in_port>=FUNNEL_PORTS))return EINVAL;
	spinlock_lock(&funnel->lock);
	if(funnel->refs[in_port]==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(funnel->refs[in_port]++==0){
		if(funnel->dynamic&&funnel->active_ports==0&&
		(r=amba_device_power_get(&funnel->amba))!=0){
			funnel->refs[in_port]--;
			goto done;
		}
		if(funnel->dynamic&&funnel->active_ports==0&&
		(r=coresight_claim_device(funnel->csdev))!=0){
			(void)amba_device_power_put(&funnel->amba);
			funnel->refs[in_port]--;
			goto done;
		}
		if(funnel->dynamic){
			coresight_unlock(funnel->amba.base);
			value=mmio_read32(funnel->amba.base+FUNNEL_FUNCTL);
			value=(value&~FUNNEL_HOLDTIME_MASK)|FUNNEL_HOLDTIME|
				(uint32_t)BIT(in_port);
			mmio_write32(funnel->amba.base+FUNNEL_FUNCTL,value);
			mmio_write32(funnel->amba.base+FUNNEL_PRICTL,funnel->priority);
			coresight_lock(funnel->amba.base);
		}
		funnel->active_ports++;
	}
	done:
	spinlock_unlock(&funnel->lock);
	return r;
}

static int funnel_disable(
	coresight_device*csdev,unsigned in_port,unsigned out_port
){
	coresight_funnel*funnel=coresight_get_private(csdev);
	uint32_t value;
	(void)out_port;
	if(unlikely(!funnel||in_port>=FUNNEL_PORTS))return EINVAL;
	spinlock_lock(&funnel->lock);
	if(unlikely(!funnel->refs[in_port])){
		spinlock_unlock(&funnel->lock);
		return EINVAL;
	}
	if(--funnel->refs[in_port]==0){
		if(funnel->dynamic){
			coresight_unlock(funnel->amba.base);
			value=mmio_read32(funnel->amba.base+FUNNEL_FUNCTL);
			mmio_write32(funnel->amba.base+FUNNEL_FUNCTL,value&~(uint32_t)BIT(in_port));
			coresight_lock(funnel->amba.base);
		}
		funnel->active_ports--;
		if(funnel->dynamic&&!funnel->active_ports){
			coresight_disclaim_device(funnel->csdev);
			(void)amba_device_power_put(&funnel->amba);
		}
	}
	spinlock_unlock(&funnel->lock);
	return 0;
}

static const coresight_ops funnel_ops={
	.link_enable=funnel_enable,
	.link_disable=funnel_disable,
};

static int funnel_probe(device*dev){
	const coresight_funnel_match*match;
	coresight_funnel*funnel;
	coresight_desc desc;
	int r;
	if(unlikely(!dev||!(funnel=dev->data)||!dev->of.match||
	!(match=dev->of.match->data)))return EINVAL;
	memzero(funnel,sizeof(*funnel));
	funnel->dev=dev,funnel->dynamic=match->dynamic;
	spinlock_init(&funnel->lock);
	(void)of_read_u32(&dev->of,"arm,priority",&funnel->priority);
	if(funnel->dynamic){
		if((r=amba_device_init(&funnel->amba,dev,funnel_ids,ARRAY_SIZE(funnel_ids)))!=0)return r;
		funnel->amba_ready=true;
		coresight_disclaim(funnel->amba.base);
	}
	desc=(coresight_desc){
		.dev=dev,
		.amba=match->dynamic?&funnel->amba:NULL,
		.type=CORESIGHT_DEV_LINK,
		.ops=&funnel_ops,
		.private=funnel,
	};
	if(!(funnel->csdev=coresight_register(&desc))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if(funnel->dynamic)amba_device_power_put(&funnel->amba);
	return 0;

	fail:
	if(funnel->amba_ready){
		(void)amba_device_cleanup(&funnel->amba);
		funnel->amba_ready=false;
	}
	return r;
}

static int funnel_remove(device*dev){
	coresight_funnel*funnel=dev?dev->data:NULL;
	int r;
	if(unlikely(!funnel))return EINVAL;
	if(funnel->csdev){
		if((r=coresight_unregister(funnel->csdev))!=0)return r;
		funnel->csdev=NULL;
	}
	if(funnel->amba_ready){
		if((r=amba_device_cleanup(&funnel->amba))!=0)return r;
		funnel->amba_ready=false;
	}
	return 0;
}

static const coresight_funnel_match funnel_dynamic={.dynamic=true};
static const coresight_funnel_match funnel_static={.dynamic=false};
static of_match funnel_matches[]={
	{.compatible="arm,coresight-dynamic-funnel",.data=&funnel_dynamic},
	{.compatible="arm,coresight-funnel",.data=&funnel_dynamic},
	{.compatible="arm,coresight-static-funnel",.data=&funnel_static},
	{NULL,NULL},
};

static driver coresight_funnel_driver={
	.id="coresight-funnel",
	.name="Arm CoreSight funnel",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(coresight_funnel),
	.of=funnel_matches,
	.probe=funnel_probe,
	.remove=funnel_remove,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(coresight_funnel_driver);
