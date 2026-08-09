/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel clock framework
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>

static spinlock clock_lock=spinlock_initiator;
static clk_provider*providers;
static clk_hw*clocks;
static clk*handles;

static void hw_unprepare(clk_hw*hw);
static void hw_disable(clk_hw*hw);

static clk_hw*hw_parent(clk_hw*hw){
	unsigned id=0;
	if(!hw||!hw->num_parents||!hw->parents)return NULL;
	if(hw->ops&&hw->ops->get_parent)id=hw->ops->get_parent(hw);
	return id<hw->num_parents?hw->parents[id]:NULL;
}

int clk_hw_register(clk_hw*hw){
	clk_hw*it;
	if(unlikely(!hw||!hw->name||!hw->ops))RET(EINVAL);
	spinlock_lock(&clock_lock);
	for(it=clocks;it;it=it->next)if(it==hw||strcmp(it->name,hw->name)==0)break;
	if(it){
		spinlock_unlock(&clock_lock);
		RET(EEXIST);
	}
	hw->next=clocks;
	clocks=hw;
	spinlock_unlock(&clock_lock);
	return 0;
}

int clk_hw_unregister(clk_hw*hw){
	clk_hw**it;
	clk*handle;
	if(unlikely(!hw))RET(EINVAL);
	spinlock_lock(&clock_lock);
	for(handle=handles;handle;handle=handle->next)if(handle->hw==hw)break;
	if(handle||hw->prepare_count||hw->enable_count){
		spinlock_unlock(&clock_lock);
		RET(EBUSY);
	}
	for(it=&clocks;*it&&*it!=hw;it=&(*it)->next);
	if(!*it){
		spinlock_unlock(&clock_lock);
		RET(ENOENT);
	}
	*it=hw->next;
	hw->next=NULL;
	spinlock_unlock(&clock_lock);
	return 0;
}

clk_hw*clk_provider_simple_xlate(clk_provider*provider,const uint32_t*args,unsigned count){
	unsigned id=0;
	if(!provider||count!=provider->clock_cells)return NULL;
	if(count)id=args[0];
	return id<provider->num_clocks?provider->clocks[id]:NULL;
}

int clk_provider_register(clk_provider*provider){
	clk_provider*it;
	unsigned i;
	if(unlikely(!provider||!provider->dev||!provider->clocks||!provider->num_clocks))RET(EINVAL);
	if(unlikely(provider->clock_cells>OF_MAX_PHANDLE_ARGS))RET(E2BIG);
	spinlock_lock(&clock_lock);
	for(it=providers;it;it=it->next)if(it==provider||it->dev==provider->dev)break;
	if(it){
		spinlock_unlock(&clock_lock);
		RET(EEXIST);
	}
	for(i=0;i<provider->num_clocks;i++)if(provider->clocks[i])provider->clocks[i]->provider=provider;
	provider->next=providers;
	providers=provider;
	provider->registered=true;
	spinlock_unlock(&clock_lock);
	return 0;
}

int clk_provider_unregister(clk_provider*provider){
	clk_provider**it;
	clk*handle;
	if(unlikely(!provider))RET(EINVAL);
	spinlock_lock(&clock_lock);
	for(handle=handles;handle;handle=handle->next)
		if(handle->hw&&handle->hw->provider==provider)break;
	if(handle){
		spinlock_unlock(&clock_lock);
		RET(EBUSY);
	}
	for(it=&providers;*it&&*it!=provider;it=&(*it)->next);
	if(!*it){
		spinlock_unlock(&clock_lock);
		RET(ENOENT);
	}
	*it=provider->next;
	provider->next=NULL;
	provider->registered=false;
	spinlock_unlock(&clock_lock);
	return 0;
}

static clk_hw*provider_lookup(device*dev,const uint32_t*args,unsigned count){
	clk_provider*provider;
	clk_provider_xlate xlate;
	spinlock_lock(&clock_lock);
	for(provider=providers;provider;provider=provider->next)
		if(provider->registered&&provider->dev==dev)break;
	xlate=provider?(provider->xlate?:clk_provider_simple_xlate):NULL;
	spinlock_unlock(&clock_lock);
	return xlate?xlate(provider,args,count):NULL;
}

static clk*clk_get_internal(device*consumer,const char*id,unsigned index,
	bool optional
){
	int r;
	clk*clock;
	clk_hw*hw;
	device*provider_dev;
	of_phandle_args args;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(id)r=of_parse_phandle_with_args_by_name(&consumer->of,"clocks","#clock-cells","clock-names",id,&args);
	else r=of_parse_phandle_with_args(&consumer->of,"clocks","#clock-cells",
		(int)index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){errno=0;return NULL;}
		EPRET(r);
	}
	provider_dev=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider_dev||provider_dev->status!=DEVICE_STARTED)EPRET(EPROBE_DEFER);
	hw=provider_lookup(provider_dev,args.args,(unsigned)args.args_count);
	if(!hw)EPRET(EPROBE_DEFER);
	if(unlikely(!(clock=zalloc(sizeof(*clock)))))EPRET(ENOMEM);
	clock->hw=hw;
	clock->consumer=consumer;
	spinlock_lock(&clock_lock);
	clock->next=handles;
	handles=clock;
	spinlock_unlock(&clock_lock);
	return clock;
}

clk*clk_get(device*consumer,const char*id){
	return clk_get_internal(consumer,id,0,false);
}
clk*clk_get_index(device*consumer,unsigned index){
	if(unlikely(index>INT_MAX))EPRET(EOVERFLOW);
	return clk_get_internal(consumer,NULL,index,false);
}
clk*clk_get_optional(device*consumer,const char*id){
	return clk_get_internal(consumer,id,0,true);
}

void clk_put(clk*clock){
	clk**it;
	if(!clock)return;
	spinlock_lock(&clock_lock);
	for(it=&handles;*it&&*it!=clock;it=&(*it)->next);
	if(*it)*it=clock->next;
	spinlock_unlock(&clock_lock);
	free(clock);
}

static int hw_prepare(clk_hw*hw){
	int r=0;
	clk_hw*parent;
	bool first;
	if(unlikely(!hw))return EINVAL;
	spinlock_lock(&clock_lock);
	first=hw->prepare_count++==0;
	spinlock_unlock(&clock_lock);
	if(!first)return 0;
	parent=hw_parent(hw);
	if(parent&&(r=hw_prepare(parent))!=0)goto fail;
	if(hw->ops&&hw->ops->prepare&&(r=hw->ops->prepare(hw))!=0){
		if(parent)hw_unprepare(parent);
		goto fail;
	}
	return 0;
fail:
	spinlock_lock(&clock_lock);
	hw->prepare_count--;
	spinlock_unlock(&clock_lock);
	return r;
}

static void hw_unprepare(clk_hw*hw){
	clk_hw*parent;
	bool last=false;
	if(!hw)return;
	spinlock_lock(&clock_lock);
	if(hw->prepare_count)last=--hw->prepare_count==0;
	spinlock_unlock(&clock_lock);
	if(!last)return;
	if(hw->ops&&hw->ops->unprepare)hw->ops->unprepare(hw);
	parent=hw_parent(hw);
	if(parent)hw_unprepare(parent);
}

int clk_prepare(clk*clock){return clock&&clock->hw?hw_prepare(clock->hw):SETERR(EINVAL);}
void clk_unprepare(clk*clock){if(clock)hw_unprepare(clock->hw);}

static int hw_enable(clk_hw*hw){
	int r=0;
	clk_hw*parent;
	bool first;
	if(unlikely(!hw))return EINVAL;
	spinlock_lock(&clock_lock);
	first=hw->enable_count++==0;
	spinlock_unlock(&clock_lock);
	if(!first)return 0;
	parent=hw_parent(hw);
	if(parent&&(r=hw_enable(parent))!=0)goto fail;
	if(hw->ops&&hw->ops->enable&&(r=hw->ops->enable(hw))!=0){
		if(parent)hw_disable(parent);
		goto fail;
	}
	return 0;
fail:
	spinlock_lock(&clock_lock);
	hw->enable_count--;
	spinlock_unlock(&clock_lock);
	return r;
}

static void hw_disable(clk_hw*hw){
	clk_hw*parent;
	bool last=false;
	if(!hw)return;
	spinlock_lock(&clock_lock);
	if(hw->enable_count)last=--hw->enable_count==0;
	spinlock_unlock(&clock_lock);
	if(!last)return;
	if(hw->ops&&hw->ops->disable)hw->ops->disable(hw);
	parent=hw_parent(hw);
	if(parent)hw_disable(parent);
}

int clk_enable(clk*clock){return clock&&clock->hw?hw_enable(clock->hw):SETERR(EINVAL);}
void clk_disable(clk*clock){if(clock)hw_disable(clock->hw);}
int clk_prepare_enable(clk*clock){int r;if((r=clk_prepare(clock))!=0)return r;if((r=clk_enable(clock))!=0)clk_unprepare(clock);return r;}
void clk_disable_unprepare(clk*clock){clk_disable(clock);clk_unprepare(clock);}
int clk_is_enabled(clk*clock){
	if(unlikely(!clock||!clock->hw))RET(EINVAL);
	if(clock->hw->ops&&clock->hw->ops->is_enabled)return clock->hw->ops->is_enabled(clock->hw);
	return clock->hw->enable_count!=0;
}

static uint64_t hw_get_rate(clk_hw*hw){
	uint64_t parent_rate=0;
	clk_hw*parent;
	if(!hw)return 0;
	parent=hw_parent(hw);
	if(parent)parent_rate=hw_get_rate(parent);
	return hw->ops&&hw->ops->recalc_rate?hw->ops->recalc_rate(hw,parent_rate):parent_rate;
}

uint64_t clk_get_rate(clk*clock){if(unlikely(!clock||!clock->hw)){SETERR(EINVAL);return 0;}return hw_get_rate(clock->hw);}

int64_t clk_round_rate(clk*clock,uint64_t rate){
	uint64_t parent_rate;
	if(unlikely(!clock||!clock->hw))return -SETERR(EINVAL);
	parent_rate=hw_get_rate(hw_parent(clock->hw));
	if(clock->hw->ops&&clock->hw->ops->round_rate)return clock->hw->ops->round_rate(clock->hw,rate,&parent_rate);
	return (int64_t)clk_get_rate(clock);
}

static int hw_set_rate(clk_hw*hw,uint64_t rate){
	int r;
	uint64_t parent_rate;
	clk_hw*parent;
	if(unlikely(!hw))return EINVAL;
	parent=hw_parent(hw);
	parent_rate=hw_get_rate(parent);
	if(hw->flags&CLK_SET_RATE_PARENT){
		uint64_t wanted=rate;
		if(hw->ops&&hw->ops->round_rate){
			int64_t rounded=hw->ops->round_rate(hw,rate,&wanted);
			if(rounded<0)return (int)-rounded;
		}
		if(parent&&(r=hw_set_rate(parent,wanted))!=0)return r;
		parent_rate=hw_get_rate(parent);
	}
	if(!hw->ops||!hw->ops->set_rate)return hw_get_rate(hw)==rate?0:ENOTSUP;
	return hw->ops->set_rate(hw,rate,parent_rate);
}

int clk_set_rate(clk*clock,uint64_t rate){if(unlikely(!clock||!clock->hw))RET(EINVAL);return hw_set_rate(clock->hw,rate);}
clk_hw*clk_get_parent(clk*clock){if(unlikely(!clock||!clock->hw)){SETERR(EINVAL);return NULL;}return hw_parent(clock->hw);}

int clk_set_parent(clk*clock,clk_hw*parent){
	int r;
	unsigned i;
	clk_hw*hw,*old;
	bool prepared,enabled;
	if(unlikely(!clock||!(hw=clock->hw)||!parent))RET(EINVAL);
	if(!hw->ops||!hw->ops->set_parent)RET(ENOTSUP);
	for(i=0;i<hw->num_parents;i++)if(hw->parents[i]==parent)break;
	if(i==hw->num_parents)RET(EINVAL);
	old=hw_parent(hw);
	if(old==parent)return 0;
	spinlock_lock(&clock_lock);
	prepared=hw->prepare_count!=0;
	enabled=hw->enable_count!=0;
	spinlock_unlock(&clock_lock);
	if(prepared&&(r=hw_prepare(parent))!=0)return r;
	if(enabled&&(r=hw_enable(parent))!=0){
		if(prepared)hw_unprepare(parent);
		return r;
	}
	if((r=hw->ops->set_parent(hw,i))!=0){
		if(enabled)hw_disable(parent);
		if(prepared)hw_unprepare(parent);
		return r;
	}
	if(enabled&&old)hw_disable(old);
	if(prepared&&old)hw_unprepare(old);
	return 0;
}

void*clk_get_private(clk*clock){return clock&&clock->hw?clock->hw->private:NULL;}

static clock_driver*legacy_driver(device*dev){
	if(!dev||!dev->driver){SETERR(EINVAL);return NULL;}
	if(dev->status!=DEVICE_STARTED){SETERR(ESRCH);return NULL;}
	if(dev->driver->type!=DRIVER_CLOCK){SETERR(EBADF);return NULL;}
	return (clock_driver*)dev->driver;
}

int clock_call_enable_locked(device*dev,uint64_t id){clock_driver*drv=legacy_driver(dev);if(!drv)return errno;if(drv->enable)return drv->enable(dev,id);RET(ENOTSUP);}
int clock_call_enable(device*dev,uint64_t id){return clock_call_enable_locked(dev,id);}
int clock_call_disable_locked(device*dev,uint64_t id){clock_driver*drv=legacy_driver(dev);if(!drv)return errno;if(drv->disable)return drv->disable(dev,id);RET(ENOTSUP);}
int clock_call_disable(device*dev,uint64_t id){return clock_call_disable_locked(dev,id);}
int clock_call_get_rate_locked(device*dev,uint64_t id,uint64_t*out){clock_driver*drv=legacy_driver(dev);if(out)*out=0;if(!drv)return errno;if(drv->get_rate)return drv->get_rate(dev,id,out);RET(ENOTSUP);}
int clock_call_get_rate(device*dev,uint64_t id,uint64_t*out){return clock_call_get_rate_locked(dev,id,out);}
int clock_call_set_rate_locked(device*dev,uint64_t id,uint64_t in){clock_driver*drv=legacy_driver(dev);if(!drv)return errno;if(drv->set_rate)return drv->set_rate(dev,id,in);RET(ENOTSUP);}
int clock_call_set_rate(device*dev,uint64_t id,uint64_t in){return clock_call_set_rate_locked(dev,id,in);}
