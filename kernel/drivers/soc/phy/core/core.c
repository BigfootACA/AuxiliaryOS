/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic PHY framework modelled after Linux PHY.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>

static spinlock phy_lock=spinlock_initiator;
static phy_provider*phy_providers;

#define PICOSECONDS_PER_SECOND 1000000000000ULL

static int phy_mipi_dphy_calc_config(
	uint64_t pixel_clock,unsigned bpp,
	unsigned lanes,uint64_t hs_clk_rate,phy_configure_opts_mipi_dphy*config
){
	uint64_t ui,trail;
	if(unlikely(!config||!lanes||lanes>4))RET(EINVAL);
	if(!hs_clk_rate){
		if(unlikely(!pixel_clock||!bpp||pixel_clock>UINT64_MAX/bpp))
			RET(EINVAL);
		hs_clk_rate=pixel_clock*bpp/lanes;
	}
	if(unlikely(!hs_clk_rate))RET(EINVAL);
	ui=(PICOSECONDS_PER_SECOND+hs_clk_rate-1U)/hs_clk_rate;
	if(unlikely(ui>UINT32_MAX))RET(ERANGE);
	memzero(config,sizeof(*config));
	config->clk_post=(uint32_t)MIN(60000ULL+52U*ui,UINT32_MAX);
	config->clk_pre=8;
	config->clk_prepare=38000;
	config->clk_settle=95000;
	config->clk_trail=60000;
	config->clk_zero=262000;
	config->hs_exit=100000;
	config->hs_prepare=(uint32_t)MIN(40000ULL+4U*ui,UINT32_MAX);
	config->hs_zero=(uint32_t)MIN(105000ULL+6U*ui,UINT32_MAX);
	config->hs_settle=(uint32_t)MIN(85000ULL+6U*ui,UINT32_MAX);
	config->hs_skip=40000;
	trail=MAX(32U*ui,60000ULL+16U*ui);
	config->hs_trail=(uint32_t)MIN(trail,UINT32_MAX);
	config->init=100;
	config->lpx=50000;
	config->ta_get=5U*config->lpx;
	config->ta_go=4U*config->lpx;
	config->ta_sure=config->lpx;
	config->wakeup=1000;
	config->hs_clk_rate=hs_clk_rate;
	config->lp_clk_rate=20000000U;
	config->lanes=(uint8_t)lanes;
	return 0;
}

int phy_mipi_dphy_get_default_config(
	uint64_t pixel_clock,unsigned bpp,
	unsigned lanes,phy_configure_opts_mipi_dphy*config
){
	return phy_mipi_dphy_calc_config(pixel_clock,bpp,lanes,0,config);
}

int phy_mipi_dphy_get_default_config_for_hsclk(
	uint64_t hs_clk_rate,
	unsigned lanes,phy_configure_opts_mipi_dphy*config
){
	return phy_mipi_dphy_calc_config(0,0,lanes,hs_clk_rate,config);
}

int phy_mipi_dphy_config_validate(const phy_configure_opts_mipi_dphy*config){
	uint64_t ui;
	bool invalid;
	if(unlikely(!config||!config->hs_clk_rate||!config->lanes||config->lanes>4))RET(EINVAL);
	ui=(PICOSECONDS_PER_SECOND+config->hs_clk_rate-1U)/
		config->hs_clk_rate;
	invalid=config->clk_miss>60000U||
	config->clk_post<60000ULL+52U*ui||config->clk_pre<8U||
	config->clk_prepare<38000U||config->clk_prepare>95000U||
	config->clk_settle<95000U||config->clk_settle>300000U||
	config->clk_term_en>38000U||config->clk_trail<60000U||
	(uint64_t)config->clk_prepare+config->clk_zero<300000U||
	config->d_term_en>35000ULL+4U*ui||
	config->eot>105000ULL+12U*ui||config->hs_exit<100000U||
	config->hs_prepare<40000ULL+4U*ui||
	config->hs_prepare>85000ULL+6U*ui||
	(uint64_t)config->hs_prepare+config->hs_zero<145000ULL+10U*ui||
	config->hs_settle<85000ULL+6U*ui||
	config->hs_settle>145000ULL+10U*ui||
	config->hs_skip<40000U||config->hs_skip>55000ULL+4U*ui||
	config->hs_trail<MAX(8U*ui,60000ULL+4U*ui)||
	config->init<100U||config->lpx<50000U||
	config->ta_get!=5U*config->lpx||
	config->ta_go!=4U*config->lpx||
	config->ta_sure<config->lpx||
	config->ta_sure>2U*config->lpx||config->wakeup<1000U;
	if(invalid)RET(EINVAL);
	return 0;
}

static phy*phy_simple_xlate(
	phy_provider*provider,const uint32_t*args,unsigned count
){
	unsigned id=0;
	if(!provider||count!=provider->cells)return NULL;
	if(count)id=args[0];
	return id<provider->count?provider->phys[id]:NULL;
}

int phy_provider_register(phy_provider*provider){
	phy_provider*it;
	if(unlikely(!provider||!provider->dev||!provider->phys||!provider->count||provider->cells>OF_MAX_PHANDLE_ARGS))RET(EINVAL);
	spinlock_lock(&phy_lock);
	for(it=phy_providers;it;it=it->next)
		if(it==provider||it->dev==provider->dev)break;
	if(it){
		spinlock_unlock(&phy_lock);
		RET(EEXIST);
	}
	for(unsigned i=0;i<provider->count;i++)if(provider->phys[i]){
		provider->phys[i]->dev=provider->dev;
		provider->phys[i]->id=i,provider->phys[i]->registered=true;
	}
	provider->next=phy_providers,phy_providers=provider;
	provider->registered=true;
	spinlock_unlock(&phy_lock);
	return 0;
}

int phy_provider_unregister(phy_provider*provider){
	phy_provider**at;
	if(unlikely(!provider))RET(EINVAL);
	spinlock_lock(&phy_lock);
	for(unsigned i=0;i<provider->count;i++)if(provider->phys[i]&&
	(provider->phys[i]->init_count||provider->phys[i]->power_count)){
		spinlock_unlock(&phy_lock);RET(EBUSY);
	}
	for(at=&phy_providers;*at&&*at!=provider;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&phy_lock);
		RET(ENOENT);
	}
	*at=provider->next,provider->next=NULL,provider->registered=false;
	for(unsigned i=0;i<provider->count;i++)if(provider->phys[i])
		provider->phys[i]->registered=false;
	spinlock_unlock(&phy_lock);
	return 0;
}

static phy*phy_resolve_args(device*consumer,const of_phandle_args*args){
	phy_provider*provider;
	phy_xlate_fn xlate;
	device*provider_dev;
	phy*lane=NULL;
	fdt tree;
	if(unlikely(!consumer||!args))EPRET(EINVAL);
	tree=of_node_get_fdt((of_node*)&args->node);
	provider_dev=device_find_by_node(tree,args->node.node);
	spinlock_lock(&phy_lock);
	for(provider=phy_providers;provider;provider=provider->next){
		if(!provider->registered||provider->dev->status!=DEVICE_STARTED)continue;
		if(provider_dev&&provider->dev==provider_dev)break;
		if(of_node_get_fdt(&provider->dev->of)!=tree)continue;
		for(unsigned i=0;i<provider->count;i++){
			phy*candidate=provider->phys[i];
			if(candidate&&candidate->of_node_valid&&candidate->of_node==args->node.node){
				lane=candidate;
				break;
			}
		}
		if(lane)break;
	}
	xlate=NULL;
	if(provider&&!lane){
		xlate=provider->xlate;
		if(!xlate)xlate=phy_simple_xlate;
	}
	spinlock_unlock(&phy_lock);
	if(!lane)lane=xlate?xlate(provider,args->args,(unsigned)args->args_count):NULL;
	if(!lane)EPRET(EPROBE_DEFER);
	lane->consumer=consumer;
	return lane;
}

static phy*phy_get_int(device*consumer,const char*name,bool optional){
	of_phandle_args args;
	fdt tree;
	int index=0,r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(name){
		tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		index=fdt_stringlist_search(tree,consumer->of.node,"phy-names",name);
		if(index<0){
			if(optional){
				errno=0;
				return NULL;
			}
			EPRET(ENOENT);
		}
	}
	r=of_parse_phandle_with_args(&consumer->of,"phys","#phy-cells",index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	return phy_resolve_args(consumer,&args);
}

phy*phy_get(device*consumer,const char*name){
	return phy_get_int(consumer,name,false);
}

phy*phy_get_optional(device*consumer,const char*name){
	return phy_get_int(consumer,name,true);
}

phy*phy_get_fixed(device*consumer,const char*property,unsigned index,unsigned cells){
	return phy_get_fixed_from_node(consumer,consumer?&consumer->of:NULL,property,index,cells);
}

phy*phy_get_fixed_from_node(device*consumer,of_node*node,const char*property,unsigned index,unsigned cells){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!node||!property||index>INT_MAX||cells>OF_MAX_PHANDLE_ARGS))EPRET(EINVAL);
	if((r=of_parse_phandle_with_fixed_args(node,property,(int)cells,(int)index,&args))!=0)EPRET(r);
	return phy_resolve_args(consumer,&args);
}

void phy_put(phy*lane){
	if(lane&&!lane->init_count&&!lane->power_count)lane->consumer=NULL;
}

int phy_init(phy*lane){
	int r=0;
	bool first;
	if(unlikely(!lane||!lane->registered))RET(EINVAL);
	spinlock_lock(&phy_lock),first=lane->init_count++==0,spinlock_unlock(&phy_lock);
	if(first&&lane->ops&&lane->ops->init&&(r=lane->ops->init(lane))!=0){
		spinlock_lock(&phy_lock),lane->init_count--,spinlock_unlock(&phy_lock);
	}
	return r;
}

void phy_exit(phy*lane){
	bool last=false;
	if(!lane)return;
	spinlock_lock(&phy_lock);
	if(lane->init_count)last=--lane->init_count==0;
	spinlock_unlock(&phy_lock);
	if(last&&lane->ops&&lane->ops->exit)lane->ops->exit(lane);
}

int phy_power_on(phy*lane){
	int r=0;
	bool first;
	if(unlikely(!lane||!lane->registered))RET(EINVAL);
	spinlock_lock(&phy_lock),first=lane->power_count++==0,spinlock_unlock(&phy_lock);
	if(first&&lane->ops&&lane->ops->power_on&&(r=lane->ops->power_on(lane))!=0){
		spinlock_lock(&phy_lock),lane->power_count--,spinlock_unlock(&phy_lock);
	}
	return r;
}

void phy_power_off(phy*lane){
	bool last=false;
	if(!lane)return;
	spinlock_lock(&phy_lock);
	if(lane->power_count)last=--lane->power_count==0;
	spinlock_unlock(&phy_lock);
	if(last&&lane->ops&&lane->ops->power_off)lane->ops->power_off(lane);
}

int phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	int r=0;
	if(unlikely(!lane||!lane->registered||mode==PHY_MODE_INVALID))RET(EINVAL);
	if(lane->ops&&lane->ops->set_mode)r=lane->ops->set_mode(lane,mode,submode);
	if(!r)lane->mode=mode,lane->submode=submode;
	return r;
}

int phy_configure(phy*lane,const void*options){
	if(unlikely(!lane||!lane->registered||!options))RET(EINVAL);
	if(!lane->ops||!lane->ops->configure)RET(ENOTSUP);
	return lane->ops->configure(lane,options);
}
