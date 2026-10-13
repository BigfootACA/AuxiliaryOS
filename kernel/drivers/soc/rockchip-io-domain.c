/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip GRF I/O voltage-domain support, adapted from Linux io-domain.c.
 */

#define TAG "rockchip-io-domain"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>

#define MAX_SUPPLIES 16U
#define MAX_VOLTAGE_1_8 1980000
#define MAX_VOLTAGE_3_3 3600000

typedef struct rockchip_iodomain rockchip_iodomain;
typedef struct rockchip_iodomain_supply{
	rockchip_iodomain*iod;
	regulator*reg;
	regulator_notifier notifier;
	unsigned index;
}rockchip_iodomain_supply;

typedef struct rockchip_iodomain_soc_data{
	uint32_t grf_offset;
	const char*supply_names[MAX_SUPPLIES];
	void(*init)(rockchip_iodomain*iod);
	int(*write)(rockchip_iodomain_supply*supply,int uV);
}rockchip_iodomain_soc_data;

struct rockchip_iodomain{
	device*dev;
	regmap*grf;
	const rockchip_iodomain_soc_data*soc;
	rockchip_iodomain_supply supplies[MAX_SUPPLIES];
	int(*write)(rockchip_iodomain_supply*supply,int uV);
};

static int iodomain_default_write(rockchip_iodomain_supply*supply,int uV){
	rockchip_iodomain*iod=supply?supply->iod:NULL;
	uint32_t bit,value;
	if(!iod||supply->index>=16U)return EINVAL;
	bit=BIT(supply->index);
	value=(uV>MAX_VOLTAGE_1_8?0:bit)|(bit<<16);
	return regmap_write(iod->grf,iod->soc->grf_offset,value);
}

static int rk3568_iodomain_write(rockchip_iodomain_supply*supply,int uV){
	rockchip_iodomain*iod=supply?supply->iod:NULL;
	uint32_t low,high;
	unsigned bit;
	int r;
	if(!iod)return EINVAL;
	switch(supply->index){
		case 0: /* pmuio1 is fixed by hardware */
		case 3: /* vccio2 is fixed by hardware */
			return 0;
		case 1:
			bit=1;
			low=BIT(16+bit)|(uV>MAX_VOLTAGE_1_8?0:BIT(bit));
			bit=5;
			high=BIT(16+bit)|(uV>MAX_VOLTAGE_1_8?BIT(bit):0);
			if((r=regmap_write(iod->grf,0x148,low))!=0)return r;
			return regmap_write(iod->grf,0x148,high);
		case 2:
		case 4:
		case 5:
		case 6:
		case 7:
		case 8:
			bit=supply->index-1U;
			low=BIT(16+bit)|(uV>MAX_VOLTAGE_1_8?0:BIT(bit));
			high=BIT(16+bit)|(uV>MAX_VOLTAGE_1_8?BIT(bit):0);
			if((r=regmap_write(iod->grf,0x140,low))!=0)return r;
			return regmap_write(iod->grf,0x144,high);
		default:return EINVAL;
	}
}

static int iodomain_voltage_notify(
	regulator*reg,unsigned event,const regulator_voltage_change*change,
	void*private
){
	rockchip_iodomain_supply*supply=private;
	int uV,r;
	(void)reg;
	if(!supply||!change)return EINVAL;
	if(event==REGULATOR_EVENT_PRE_VOLTAGE_CHANGE)
		uV=MAX(change->old_uV,change->max_uV);
	else if(event==REGULATOR_EVENT_VOLTAGE_CHANGE)uV=change->new_uV;
	else if(event==REGULATOR_EVENT_ABORT_VOLTAGE_CHANGE)uV=change->old_uV;
	else return 0;
	if(uV>MAX_VOLTAGE_3_3){
		dev_err(supply->iod->dev,"I/O supply %u voltage %d uV is too high",supply->index,uV);
		if(event==REGULATOR_EVENT_PRE_VOLTAGE_CHANGE)return ERANGE;
	}
	r=supply->iod->write(supply,uV);
	return event==REGULATOR_EVENT_PRE_VOLTAGE_CHANGE?r:0;
}

static void init_supply_select(
	rockchip_iodomain*iod,unsigned supply,uint32_t reg,uint32_t bit
){
	uint32_t value;
	if(supply>=MAX_SUPPLIES||!iod->supplies[supply].reg)return;
	value=bit|(bit<<16);
	if(regmap_write(iod->grf,reg,value)!=0)
		dev_warn(iod->dev,"failed to select GRF-controlled I/O supply %u",supply);
}

static void px30_init(rockchip_iodomain*iod){
	init_supply_select(iod,1,0x180,BIT(0));
}
static void rk3288_init(rockchip_iodomain*iod){
	init_supply_select(iod,2,0x24c,BIT(7));
}
static void rk3308_init(rockchip_iodomain*iod){
	init_supply_select(iod,3,0x300,BIT(8));
}
static void rk3328_init(rockchip_iodomain*iod){
	init_supply_select(iod,1,0x410,BIT(7));
}
static void rk3368_init(rockchip_iodomain*iod){
	init_supply_select(iod,2,0x43c,BIT(14));
}
static void rk3399_pmu_init(rockchip_iodomain*iod){
	init_supply_select(iod,9,0x180,BIT(8));
}

static const rockchip_iodomain_soc_data soc_px30={
	.grf_offset=0x180,
	.supply_names={NULL,"vccio6","vccio1","vccio2","vccio3","vccio4",
		"vccio5","vccio-oscgpi"},
	.init=px30_init,
};
static const rockchip_iodomain_soc_data soc_px30_pmu={
	.grf_offset=0x100,
	.supply_names={[14]="pmuio1",[15]="pmuio2"},
};
static const rockchip_iodomain_soc_data soc_rk3188={
	.grf_offset=0x104,
	.supply_names={[8]="ap0","ap1","cif","flash","vccio0","vccio1",
		"lcdc0","lcdc1"},
};
static const rockchip_iodomain_soc_data soc_rk3228={
	.grf_offset=0x418,
	.supply_names={"vccio1","vccio2","vccio3","vccio4"},
};
static const rockchip_iodomain_soc_data soc_rk3288={
	.grf_offset=0x380,
	.supply_names={"lcdc","dvp","flash0","flash1","wifi",
		"bb","audio","sdcard","gpio30","gpio1830"},
	.init=rk3288_init,
};
static const rockchip_iodomain_soc_data soc_rk3308={
	.grf_offset=0x300,
	.supply_names={"vccio0","vccio1","vccio2","vccio3","vccio4","vccio5"},
	.init=rk3308_init,
};
static const rockchip_iodomain_soc_data soc_rk3328={
	.grf_offset=0x410,
	.supply_names={"vccio1","vccio2","vccio3","vccio4","vccio5","vccio6","pmuio"},
	.init=rk3328_init,
};
static const rockchip_iodomain_soc_data soc_rk3368={
	.grf_offset=0x900,
	.supply_names={NULL,"dvp","flash0","wifi",NULL,"audio","sdcard","gpio30","gpio1830"},
	.init=rk3368_init,
};
static const rockchip_iodomain_soc_data soc_rk3368_pmu={
	.grf_offset=0x100,
	.supply_names={[4]="pmu","vop"},
};
static const rockchip_iodomain_soc_data soc_rk3399={
	.grf_offset=0xe640,
	.supply_names={"bt656","audio","sdmmc","gpio1830"},
};
static const rockchip_iodomain_soc_data soc_rk3399_pmu={
	.grf_offset=0x180,
	.supply_names={[9]="pmu1830"},
	.init=rk3399_pmu_init,
};
static const rockchip_iodomain_soc_data soc_rk3568_pmu={
	.grf_offset=0x140,
	.supply_names={"pmuio1","pmuio2","vccio1","vccio2",
		"vccio3","vccio4","vccio5","vccio6","vccio7"},
	.write=rk3568_iodomain_write,
};
static const rockchip_iodomain_soc_data soc_rv1108={
	.grf_offset=0x404,
	.supply_names={[11]="vccio1","vccio2","vccio3",
		"vccio5","vccio6"},
};
static const rockchip_iodomain_soc_data soc_rv1108_pmu={
	.grf_offset=0x104,
	.supply_names={"pmu"},
};
static const rockchip_iodomain_soc_data soc_rv1126_pmu={
	.grf_offset=0x140,
	.supply_names={NULL,"vccio1","vccio2","vccio3","vccio4",
		"vccio5","vccio6","vccio7","pmuio0","pmuio1"},
};

static void iodomain_cleanup(rockchip_iodomain*iod){
	if(!iod)return;
	for(unsigned i=MAX_SUPPLIES;i>0;i--){
		rockchip_iodomain_supply*supply=&iod->supplies[i-1U];
		if(supply->notifier.registered)
			(void)regulator_unregister_notifier(&supply->notifier);
		regulator_put(supply->reg),supply->reg=NULL;
	}
}

static int iodomain_get_regmap(rockchip_iodomain*iod){
	fdt tree=of_node_get_fdt(&iod->dev->of);
	of_node parent;
	int offset;
	if(tree&&(offset=fdt_parent_offset(tree,iod->dev->of.node))>=0){
		parent=(of_node){.fdt=iod->dev->of.fdt,.node=offset};
		iod->grf=syscon_node_to_regmap(&parent);
		if(iod->grf)return 0;
		if(errno==EPROBE_DEFER)return EPROBE_DEFER;
	}
	iod->grf=syscon_regmap_lookup_by_phandle(iod->dev,"rockchip,grf");
	return iod->grf?0:(errno?:ENODEV);
}

static int rockchip_iodomain_probe(device*dev){
	rockchip_iodomain*iod;
	unsigned configured=0;
	int r,uV;
	if(unlikely(!dev||!(iod=dev->data)||!dev->of.match))return EINVAL;
	iod->soc=dev->of.match->data;
	if(unlikely(!iod->soc))return EINVAL;
	iod->dev=dev,iod->write=iod->soc->write?:iodomain_default_write;
	if((r=iodomain_get_regmap(iod))!=0)return r;
	for(unsigned i=0;i<MAX_SUPPLIES;i++){
		rockchip_iodomain_supply*supply=&iod->supplies[i];
		const char*name=iod->soc->supply_names[i];
		if(!name)continue;
		supply->reg=regulator_get_optional(dev,name);
		if(!supply->reg){
			if(errno==ENODEV){
				errno=0;
				continue;
			}
			r=errno?:EPROBE_DEFER;goto fail;
		}
		if((uV=regulator_get_voltage(supply->reg))<0){
			r=uV;
			goto fail;
		}
		if(uV>MAX_VOLTAGE_3_3){
			r=ERANGE;
			goto fail;
		}
		supply->iod=iod,supply->index=i;
		supply->notifier=(regulator_notifier){
			.notify=iodomain_voltage_notify,
			.data=supply,
		};
		if((r=iod->write(supply,uV))!=0)goto fail;
		if((r=regulator_register_notifier(supply->reg,&supply->notifier))!=0)goto fail;
		configured++;
	}
	if(iod->soc->init)iod->soc->init(iod);
	dev_info(dev,"configured %u Rockchip I/O voltage domains",configured);
	return 0;
fail:
	iodomain_cleanup(iod);
	return r;
}

static of_match rockchip_iodomain_matches[]={
	{"rockchip,px30-io-voltage-domain",(void*)&soc_px30},
	{"rockchip,px30-pmu-io-voltage-domain",(void*)&soc_px30_pmu},
	{"rockchip,rk3188-io-voltage-domain",(void*)&soc_rk3188},
	{"rockchip,rk3228-io-voltage-domain",(void*)&soc_rk3228},
	{"rockchip,rk3288-io-voltage-domain",(void*)&soc_rk3288},
	{"rockchip,rk3308-io-voltage-domain",(void*)&soc_rk3308},
	{"rockchip,rk3328-io-voltage-domain",(void*)&soc_rk3328},
	{"rockchip,rk3368-io-voltage-domain",(void*)&soc_rk3368},
	{"rockchip,rk3368-pmu-io-voltage-domain",(void*)&soc_rk3368_pmu},
	{"rockchip,rk3399-io-voltage-domain",(void*)&soc_rk3399},
	{"rockchip,rk3399-pmu-io-voltage-domain",(void*)&soc_rk3399_pmu},
	{"rockchip,rk3568-pmu-io-voltage-domain",(void*)&soc_rk3568_pmu},
	{"rockchip,rv1108-io-voltage-domain",(void*)&soc_rv1108},
	{"rockchip,rv1108-pmu-io-voltage-domain",(void*)&soc_rv1108_pmu},
	{"rockchip,rv1126-pmu-io-voltage-domain",(void*)&soc_rv1126_pmu},
	{NULL,NULL},
};

static driver rockchip_iodomain_driver={
	.id="rockchip-io-domain",
	.name="Rockchip I/O voltage domains",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_iodomain),
	.probe=rockchip_iodomain_probe,
	.of=rockchip_iodomain_matches,
};

REGISTER_DRIVER(rockchip_iodomain_driver);
