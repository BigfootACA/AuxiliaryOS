/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-gxclkctl"
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/power/power_domain.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task.h>
#include<kernel/soc/qcom/gxclkctl.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define QCOM_GXCLKCTL_POWER_ON BIT(31)
#define QCOM_GXCLKCTL_MAX_PARENTS 3U

typedef struct qcom_gxclkctl_variant{
	const char*compatible;
	const char*domain_name;
	const char*supply_name;
	uint32_t gdsc;
	unsigned parent_count;
}qcom_gxclkctl_variant;

typedef struct qcom_gxclkctl{
	device*dev;
	uint8_t*base;
	size_t length;
	const qcom_gxclkctl_variant*variant;
	power_domain_handle*parents[QCOM_GXCLKCTL_MAX_PARENTS];
	power_domain domain;
	power_domain*domains[1];
	power_domain_provider provider;
	regulator*supply;
	bool supply_enabled;
}qcom_gxclkctl;

static const qcom_gxclkctl_variant sm8750_gxclkctl={
	.compatible="qcom,sm8750-gxclkctl",
	.domain_name="gx_clkctl_gx_gdsc",
	.gdsc=0x4024U,
	.parent_count=3U,
};

static const qcom_gxclkctl_variant sun_gxclkctl={
	.compatible="qcom,sun-gx_clkctl",
	.domain_name="gx_clkctl_gx_gdsc",
	.supply_name="vdd_gx",
	.gdsc=0U,
	.parent_count=1U,
};

static bool qcom_gxclkctl_is_on(qcom_gxclkctl*gx){
	return !!(mmio_read32(gx->base+gx->variant->gdsc)&QCOM_GXCLKCTL_POWER_ON);
}

static int qcom_gxclkctl_put_supply(qcom_gxclkctl*gx){
	int error;
	if(gx->supply_enabled){
		if((error=regulator_disable(gx->supply))!=0)return error;
		gx->supply_enabled=false;
		gx->domain.powered=false;
		gx->domain.boot_hold=false;
	}
	if(gx->supply){
		if((error=regulator_put_checked(gx->supply))!=0)return error;
		gx->supply=NULL;
	}
	return 0;
}

static int qcom_gxclkctl_power_on(power_domain*domain){
	qcom_gxclkctl*gx=domain?domain->private:NULL;
	int error;
	if(!gx||!gx->variant)return EINVAL;
	if(gx->supply&&!gx->supply_enabled){
		if((error=regulator_enable(gx->supply))!=0)return error;
		gx->supply_enabled=true;
	}
	/* GMU HFI owns GX power-on sequencing. */
	return 0;
}

static int qcom_gxclkctl_power_off(power_domain*domain){
	qcom_gxclkctl*gx=domain?domain->private:NULL;
	int error;
	if(!gx||!gx->variant)return EINVAL;
	/* The GMU must collapse GX before software releases its power domain. */
	if(qcom_gxclkctl_is_on(gx))return EBUSY;
	if(gx->supply_enabled){
		if((error=regulator_disable(gx->supply))!=0)return error;
		gx->supply_enabled=false;
	}
	return 0;
}

static const power_domain_ops qcom_gxclkctl_domain_ops={
	.power_on=qcom_gxclkctl_power_on,
	.power_off=qcom_gxclkctl_power_off,
};

int qcom_gxclkctl_force_off(power_domain_handle*handle){
	qcom_gxclkctl*gx;
	uint64_t start;
	uint32_t value;
	if(!handle||!handle->domain||handle->domain->ops!=&qcom_gxclkctl_domain_ops||
		!handle->enable_count||!(gx=handle->domain->private))return EINVAL;
	value=mmio_read32(gx->base+gx->variant->gdsc);
	mmio_write32(gx->base+gx->variant->gdsc,value|BIT(0));
	mem_barrier();
	start=timer_read_milliseconds();
	do{
		if(!qcom_gxclkctl_is_on(gx))return 0;
		cpu_relax();
	}while(timer_read_milliseconds()-start<10U);
	return ETIMEDOUT;
}

static int qcom_gxclkctl_parent_count(device*dev,unsigned*count){
	int result;
	if(!dev||!count)return EINVAL;
	result=of_count_phandle_with_args(&dev->of,"power-domains","#power-domain-cells");
	if(result<0)return -result;
	*count=(unsigned)result;
	return 0;
}

static int qcom_gxclkctl_probe(device*dev){
	qcom_gxclkctl*gx=dev?dev->data:NULL;
	const qcom_gxclkctl_variant*variant=dev&&dev->of.match?dev->of.match->data:NULL;
	device_mem*mem=dev?dev->res:NULL;
	unsigned parent_count;
	int error;
	if(!gx||!variant||!mem)return EINVAL;
	if((error=qcom_gxclkctl_parent_count(dev,&parent_count))!=0)return error;
	if(parent_count!=variant->parent_count||parent_count>QCOM_GXCLKCTL_MAX_PARENTS)return EINVAL;
	if(mem->length>SIZE_MAX||mem->base>(uint64_t)(uintptr_t)-1)return EOVERFLOW;
	if(mem->length<variant->gdsc+sizeof(uint32_t))return ERANGE;
	memzero(gx,sizeof(*gx));
	gx->dev=dev;
	gx->base=(uint8_t*)(uintptr_t)mem->base;
	gx->length=(size_t)mem->length;
	gx->variant=variant;
	if(variant->supply_name){
		gx->supply=regulator_get(dev,variant->supply_name);
		if(!gx->supply){
			error=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	for(unsigned index=0;index<parent_count;index++){
		gx->parents[index]=power_domain_get_index(dev,index);
		if(!gx->parents[index]){
			error=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	gx->domain=(power_domain){
		.name=variant->domain_name,
		.id=0U,
		.ops=&qcom_gxclkctl_domain_ops,
		.private=gx,
		.powered=qcom_gxclkctl_is_on(gx),
	};
	gx->domains[0]=&gx->domain;
	if(gx->domain.powered&&(error=qcom_gxclkctl_power_on(&gx->domain))!=0)goto fail;
	for(unsigned index=0;index<parent_count;index++)
		if((error=power_domain_add_parent(&gx->domain,gx->parents[index]->domain))!=0)goto fail;
	gx->provider=(power_domain_provider){
		.dev=dev,
		.domains=gx->domains,
		.num_domains=ARRAY_SIZE(gx->domains),
		.power_domain_cells=1U,
		.of_fdt=of_node_get_fdt(&dev->of),
		.of_node=dev->of.node,
		.of_node_valid=true,
	};
	if((error=power_domain_provider_register(&gx->provider))!=0)goto fail;
	dev_info(dev,"%s: GMU controlled GX power domain",variant->compatible);
	return 0;
fail:
	if(gx->supply){
		int cleanup=qcom_gxclkctl_put_supply(gx);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
	}
	for(unsigned index=0;index<parent_count;index++)
		if(gx->parents[index])power_domain_put(gx->parents[index]);
	memzero(gx,sizeof(*gx));
	return error;
}

static int qcom_gxclkctl_remove(device*dev){
	qcom_gxclkctl*gx=dev?dev->data:NULL;
	bool published;
	int error;
	if(!gx||!gx->variant)return EINVAL;
	if(qcom_gxclkctl_is_on(gx))return EBUSY;
	published=gx->provider.registered;
	if(gx->provider.registered&&(error=power_domain_provider_unregister(&gx->provider))!=0)return error;
	if(gx->supply){
		if((error=qcom_gxclkctl_put_supply(gx))!=0){
			if(published){
				int restore=power_domain_provider_register(&gx->provider);
				if(restore)return restore;
			}
			return error;
		}
	}
	for(unsigned index=0;index<gx->variant->parent_count;index++){
		if(gx->parents[index])power_domain_put(gx->parents[index]);
		gx->parents[index]=NULL;
	}
	gx->base=NULL;
	gx->length=0;
	gx->variant=NULL;
	return 0;
}

static const of_match qcom_gxclkctl_matches[]={
	{"qcom,sm8750-gxclkctl",&sm8750_gxclkctl},
	{"qcom,sun-gx_clkctl",&sun_gxclkctl},
	{NULL,NULL},
};

static driver qcom_gxclkctl_driver={
	.id="qcom-gxclkctl",
	.name="Qualcomm GX clock controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_gxclkctl),
	.of=(of_match*)qcom_gxclkctl_matches,
	.features={.mmio=true,.translatable=true},
	.probe=qcom_gxclkctl_probe,
	.remove=qcom_gxclkctl_remove,
};

REGISTER_DRIVER(qcom_gxclkctl_driver);
