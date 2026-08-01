/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Regulator framework
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/regulator.h>

#define REGULATOR_MAX_DEPTH 32

struct regulator_dev{
	const regulator_desc*desc;
	device*dev;
	void*driver_data;
	regulation_constraints constraints;
	regulator_dev*supply;
	mutex lock;
	unsigned use_count;
	unsigned open_count;
	bool registered;
};

struct regulator{
	regulator_dev*rdev;
	device*consumer;
};

static list_ext*regulators;
static spinlock regulator_lock=spinlock_initiator;

static regulator_dev*find_rdev_by_dev_locked(device*dev){
	list_ext*l;
	if((l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(rdev,l,regulator_dev*);
		if(rdev&&rdev->registered&&rdev->dev==dev)return rdev;
	}while((l=list_next_ext(l)));
	return NULL;
}

static regulator_dev*find_rdev_by_name_locked(const char*name){
	list_ext*l;
	if((l=list_first_ext(regulators)))do{
		LIST_DATA_DECLARE(rdev,l,regulator_dev*);
		if(!rdev||!rdev->registered||!rdev->desc->name)continue;
		if(strcmp(rdev->desc->name,name)==0)return rdev;
	}while((l=list_next_ext(l)));
	return NULL;
}

static int lookup_supply_node(device*consumer,const char*id,device**provider){
	char prop[128];
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!id||!*id||!provider))return EINVAL;
	if(snprintf(prop,sizeof(prop),"%s-supply",id)>=(int)sizeof(prop))return ENAMETOOLONG;
	r=of_parse_phandle_with_fixed_args(&consumer->of,prop,0,0,&args);
	if(r)return r;
	if(unlikely(!(*provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node))))
		return EPROBE_DEFER;
	return 0;
}

static int resolve_parent(regulator_dev*rdev){
	device*provider;
	regulator_dev*supply;
	int r;
	if(!rdev->desc->supply_name||!*rdev->desc->supply_name)return 0;
	if(rdev->supply)return 0;
	r=lookup_supply_node(rdev->dev,rdev->desc->supply_name,&provider);
	if(r)return r==ENOENT?EPROBE_DEFER:r;
	spinlock_lock(&regulator_lock);
	supply=find_rdev_by_dev_locked(provider);
	spinlock_unlock(&regulator_lock);
	if(!supply)return EPROBE_DEFER;
	if(supply==rdev)return ELOOP;
	rdev->supply=supply;
	return 0;
}

static int voltage_at(regulator_dev*rdev,unsigned selector){
	uint64_t uv;
	if(unlikely(selector>=rdev->desc->n_voltages))return EINVAL;
	if(rdev->desc->ops&&rdev->desc->ops->list_voltage)
		return rdev->desc->ops->list_voltage(rdev,selector);
	if(rdev->desc->fixed_uV)return selector==0?(int)rdev->desc->fixed_uV:EINVAL;
	if(!rdev->desc->uV_step&&rdev->desc->n_voltages>1)return ENOTSUP;
	uv=(uint64_t)rdev->desc->min_uV+(uint64_t)selector*rdev->desc->uV_step;
	if(uv>INT_MAX)return ERANGE;
	return (int)uv;
}

static bool voltage_allowed(regulator_dev*rdev,int uv){
	if(uv<0)return false;
	if(rdev->constraints.min_uV&&(uint32_t)uv<rdev->constraints.min_uV)return false;
	if(rdev->constraints.max_uV&&(uint32_t)uv>rdev->constraints.max_uV)return false;
	return true;
}

static int regulator_disable_rdev_internal(regulator_dev*rdev,regulator_dev**stack,unsigned depth);

static int enable_rdev(regulator_dev*rdev,regulator_dev**stack,unsigned depth){
	const regulator_ops*ops;
	unsigned i;
	int r;
	if(unlikely(!rdev||depth>=REGULATOR_MAX_DEPTH))return ELOOP;
	for(i=0;i<depth;i++)if(stack[i]==rdev)return ELOOP;
	stack[depth]=rdev;
	if((r=resolve_parent(rdev)))return r;
	mutex_lock(&rdev->lock);
	if(rdev->use_count){
		rdev->use_count++;
		mutex_unlock(&rdev->lock);
		return 0;
	}
	mutex_unlock(&rdev->lock);
	if(rdev->supply&&(r=enable_rdev(rdev->supply,stack,depth+1)))return r;
	mutex_lock(&rdev->lock);
	if(rdev->use_count){
		rdev->use_count++;
		mutex_unlock(&rdev->lock);
		if(rdev->supply)
			regulator_disable_rdev_internal(rdev->supply,stack,depth+1);
		return 0;
	}
	ops=rdev->desc->ops;
	r=ops&&ops->enable?ops->enable(rdev):0;
	if(!r)rdev->use_count=1;
	mutex_unlock(&rdev->lock);
	if(r&&rdev->supply)
		regulator_disable_rdev_internal(rdev->supply,stack,depth+1);
	return r;
}

static int regulator_disable_rdev_internal(regulator_dev*rdev,regulator_dev**stack,unsigned depth){
	const regulator_ops*ops;
	unsigned i;
	int r=0;
	if(unlikely(!rdev||depth>=REGULATOR_MAX_DEPTH))return ELOOP;
	for(i=0;i<depth;i++)if(stack[i]==rdev)return ELOOP;
	stack[depth]=rdev;
	mutex_lock(&rdev->lock);
	if(!rdev->use_count){
		mutex_unlock(&rdev->lock);
		return EALREADY;
	}
	if(rdev->use_count>1){
		rdev->use_count--;
		mutex_unlock(&rdev->lock);
		return 0;
	}
	if(rdev->constraints.always_on){
		mutex_unlock(&rdev->lock);
		return EPERM;
	}
	ops=rdev->desc->ops;
	if(ops&&ops->disable)r=ops->disable(rdev);
	if(!r)rdev->use_count=0;
	mutex_unlock(&rdev->lock);
	if(!r&&rdev->supply){
		int pr=regulator_disable_rdev_internal(rdev->supply,stack,depth+1);
		if(pr&&pr!=EPERM&&pr!=EALREADY)r=pr;
	}
	return r;
}

static void read_constraints(regulator_dev*rdev,const regulator_config*config){
	uint32_t val;
	rdev->constraints=config->constraints;
	if(!of_read_u32(&rdev->dev->of,"regulator-min-microvolt",&val))
		rdev->constraints.min_uV=val;
	if(!of_read_u32(&rdev->dev->of,"regulator-max-microvolt",&val))
		rdev->constraints.max_uV=val;
	if(of_count_u8(&rdev->dev->of,"regulator-always-on")>=0)
		rdev->constraints.always_on=true;
	if(of_count_u8(&rdev->dev->of,"regulator-boot-on")>=0)
		rdev->constraints.boot_on=true;
}

regulator_dev*regulator_register(const regulator_desc*desc,const regulator_config*config){
	regulator_dev*rdev;
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	int r;
	if(unlikely(!desc||!desc->name||!*desc->name||!config||!config->dev))EPRET(EINVAL);
	if(unlikely(!desc->n_voltages))EPRET(EINVAL);
	if(unlikely(!(rdev=zalloc(sizeof(*rdev)))))EPRET(ENOMEM);
	rdev->desc=desc;
	rdev->dev=config->dev;
	rdev->driver_data=config->driver_data;
	mutex_init(&rdev->lock,"regulator");
	read_constraints(rdev,config);
	if(rdev->constraints.min_uV&&rdev->constraints.max_uV&&
	   rdev->constraints.min_uV>rdev->constraints.max_uV){
		free(rdev);
		EPRET(EINVAL);
	}
	spinlock_lock(&regulator_lock);
	if(find_rdev_by_dev_locked(rdev->dev)||find_rdev_by_name_locked(desc->name))r=EEXIST;
	else if(list_obj_add_new(&regulators,rdev))r=errno?:ENOMEM;
	else r=0,rdev->registered=true;
	spinlock_unlock(&regulator_lock);
	if(r){free(rdev);EPRET(r);}
	if(desc->supply_name&&(r=resolve_parent(rdev))){
		regulator_unregister(rdev);
		EPRET(r);
	}
	if(rdev->constraints.boot_on||rdev->constraints.always_on){
		memzero(stack,sizeof(stack));
		if((r=enable_rdev(rdev,stack,0))){
			regulator_unregister(rdev);
			EPRET(r);
		}
	}
	errno=0;
	return rdev;
}

int regulator_unregister(regulator_dev*rdev){
	if(unlikely(!rdev))return EINVAL;
	mutex_lock(&rdev->lock);
	spinlock_lock(&regulator_lock);
	if(!rdev->registered)errno=ENOENT;
	else if(rdev->open_count||rdev->use_count)errno=EBUSY;
	else{
		list_obj_del_data(&regulators,rdev,NULL);
		rdev->registered=false;
		errno=0;
	}
	spinlock_unlock(&regulator_lock);
	mutex_unlock(&rdev->lock);
	if(errno)return errno;
	free(rdev);
	return 0;
}

void*regulator_get_drvdata(regulator_dev*rdev){
	if(unlikely(!rdev)){errno=EINVAL;return NULL;}
	return rdev->driver_data;
}

device*regulator_get_device(regulator_dev*rdev){return rdev?rdev->dev:NULL;}
const regulator_desc*regulator_get_desc(regulator_dev*rdev){return rdev?rdev->desc:NULL;}

static regulator*get_common(device*consumer,const char*id,bool optional){
	regulator_dev*rdev=NULL;
	device*provider=NULL;
	regulator*reg;
	int r;
	if(unlikely(!id||!*id))EPRET(EINVAL);
	if(consumer){
		r=lookup_supply_node(consumer,id,&provider);
		if(r){
			if(optional&&r==ENOENT){errno=ENODEV;return NULL;}
			EPRET(r);
		}
	}
	spinlock_lock(&regulator_lock);
	rdev=provider?find_rdev_by_dev_locked(provider):find_rdev_by_name_locked(id);
	if(rdev)rdev->open_count++;
	spinlock_unlock(&regulator_lock);
	if(!rdev)EPRET(provider?EPROBE_DEFER:(optional?ENODEV:EPROBE_DEFER));
	if(unlikely(!(reg=zalloc(sizeof(*reg))))){
		spinlock_lock(&regulator_lock);
		if(rdev->open_count)rdev->open_count--;
		spinlock_unlock(&regulator_lock);
		EPRET(ENOMEM);
	}
	reg->rdev=rdev,reg->consumer=consumer;
	errno=0;
	return reg;
}

regulator*regulator_get(device*consumer,const char*id){return get_common(consumer,id,false);}
regulator*regulator_get_optional(device*consumer,const char*id){return get_common(consumer,id,true);}

void regulator_put(regulator*reg){
	if(!reg)return;
	spinlock_lock(&regulator_lock);
	if(reg->rdev->open_count)reg->rdev->open_count--;
	spinlock_unlock(&regulator_lock);
	free(reg);
}

int regulator_enable(regulator*reg){
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	memzero(stack,sizeof(stack));
	return enable_rdev(reg->rdev,stack,0);
}

int regulator_disable(regulator*reg){
	regulator_dev*stack[REGULATOR_MAX_DEPTH];
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	memzero(stack,sizeof(stack));
	return regulator_disable_rdev_internal(reg->rdev,stack,0);
}

int regulator_is_enabled(regulator*reg){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	mutex_lock(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	r=ops&&ops->is_enabled?ops->is_enabled(reg->rdev):(reg->rdev->use_count?1:0);
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_count_voltages(regulator*reg){
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	return reg->rdev->desc->n_voltages>INT_MAX?ERANGE:(int)reg->rdev->desc->n_voltages;
}

int regulator_list_voltage(regulator*reg,unsigned selector){
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	return voltage_at(reg->rdev,selector);
}

int regulator_get_voltage_sel(regulator*reg){
	const regulator_ops*ops;
	int r;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	mutex_lock(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	r=ops&&ops->get_voltage_sel?ops->get_voltage_sel(reg->rdev):
		(reg->rdev->desc->n_voltages==1?0:ENOTSUP);
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_set_voltage_sel(regulator*reg,unsigned selector){
	const regulator_ops*ops;
	int r,uv;
	if(unlikely(!reg||!reg->rdev))return EINVAL;
	if((uv=voltage_at(reg->rdev,selector))<0)return uv;
	if(!voltage_allowed(reg->rdev,uv))return EINVAL;
	mutex_lock(&reg->rdev->lock);
	ops=reg->rdev->desc->ops;
	r=ops&&ops->set_voltage_sel?ops->set_voltage_sel(reg->rdev,selector):
		(selector==0&&reg->rdev->desc->n_voltages==1?0:ENOTSUP);
	mutex_unlock(&reg->rdev->lock);
	return r;
}

int regulator_get_voltage(regulator*reg){
	int selector;
	if((selector=regulator_get_voltage_sel(reg))<0)return selector;
	return regulator_list_voltage(reg,(unsigned)selector);
}

int regulator_set_voltage(regulator*reg,int min_uV,int max_uV){
	unsigned i;
	int uv,best=-1;
	if(unlikely(!reg||!reg->rdev||min_uV<0||max_uV<min_uV))return EINVAL;
	for(i=0;i<reg->rdev->desc->n_voltages;i++){
		uv=voltage_at(reg->rdev,i);
		if(uv<0||uv<min_uV||uv>max_uV||!voltage_allowed(reg->rdev,uv))continue;
		if(best<0||uv<voltage_at(reg->rdev,(unsigned)best))best=(int)i;
	}
	if(best<0)return EINVAL;
	return regulator_set_voltage_sel(reg,(unsigned)best);
}
