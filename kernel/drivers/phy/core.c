/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Generic PHY framework modelled after Linux PHY.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/phy.h>

static spinlock phy_lock=spinlock_initiator;
static phy_provider*phy_providers;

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
	if(unlikely(!provider||!provider->dev||!provider->phys||!provider->count||
	   provider->cells>OF_MAX_PHANDLE_ARGS))RET(EINVAL);
	spinlock_lock(&phy_lock);
	for(it=phy_providers;it;it=it->next)
		if(it==provider||it->dev==provider->dev)break;
	if(it){spinlock_unlock(&phy_lock);RET(EEXIST);}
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
	if(!*at){spinlock_unlock(&phy_lock);RET(ENOENT);}
	*at=provider->next,provider->next=NULL,provider->registered=false;
	for(unsigned i=0;i<provider->count;i++)if(provider->phys[i])
		provider->phys[i]->registered=false;
	spinlock_unlock(&phy_lock);
	return 0;
}

static phy*phy_get_int(device*consumer,const char*name,bool optional){
	of_phandle_args args;
	phy_provider*provider;
	phy_xlate_fn xlate;
	device*provider_dev;
	phy*lane;
	int index=0,r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(name){
		fdt tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		index=fdt_stringlist_search(tree,consumer->of.node,"phy-names",name);
		if(index<0){if(optional){errno=0;return NULL;}EPRET(ENOENT);}
	}
	r=of_parse_phandle_with_args(&consumer->of,"phys","#phy-cells",index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){errno=0;return NULL;}
		EPRET(r);
	}
	provider_dev=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider_dev||provider_dev->status!=DEVICE_STARTED)EPRET(EPROBE_DEFER);
	spinlock_lock(&phy_lock);
	for(provider=phy_providers;provider;provider=provider->next)
		if(provider->registered&&provider->dev==provider_dev)break;
	xlate=provider?(provider->xlate?:phy_simple_xlate):NULL;
	spinlock_unlock(&phy_lock);
	lane=xlate?xlate(provider,args.args,(unsigned)args.args_count):NULL;
	if(!lane)EPRET(EPROBE_DEFER);
	return lane;
}

phy*phy_get(device*consumer,const char*name){return phy_get_int(consumer,name,false);}
phy*phy_get_optional(device*consumer,const char*name){return phy_get_int(consumer,name,true);}
void phy_put(phy*lane){(void)lane;}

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
	if(!r)lane->mode=mode;
	return r;
}

int phy_configure(phy*lane,const void*options){
	if(unlikely(!lane||!lane->registered||!options))RET(EINVAL);
	if(!lane->ops||!lane->ops->configure)RET(ENOTSUP);
	return lane->ops->configure(lane,options);
}
