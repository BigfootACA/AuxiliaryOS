/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Reset controller framework modelled after Linux reset-controller.
 */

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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/reset.h>
#include<platform.h>

static spinlock reset_lock=spinlock_initiator;
static reset_controller*reset_controllers;
static reset_control*reset_controls;

int reset_controller_register(reset_controller*controller){
	reset_controller*it;
	if(
		unlikely(
			!controller||!controller->dev||!controller->ops||!controller->count||
			(!controller->ops->assert_reset&&!controller->ops->deassert_reset&&!controller->ops->reset)
		)
	)RET(EINVAL);
	if(controller->of_node_valid&&(!controller->of_fdt||controller->of_node<0))
		RET(EINVAL);
	spinlock_lock(&reset_lock);
	for(it=reset_controllers;it;it=it->next){
		if(it==controller)break;
		if(controller->of_node_valid||it->of_node_valid){
			if(
				controller->of_node_valid&&it->of_node_valid&&
				controller->of_fdt==it->of_fdt&&controller->of_node==it->of_node
			)break;
		}else if(it->dev==controller->dev)break;
	}
	if(it){
		spinlock_unlock(&reset_lock);
		RET(EEXIST);
	}
	controller->next=reset_controllers;
	reset_controllers=controller;
	controller->registered=true;
	spinlock_unlock(&reset_lock);
	return 0;
}

int reset_controller_unregister(reset_controller*controller){
	reset_controller**at;
	reset_control*control;
	if(unlikely(!controller))RET(EINVAL);
	spinlock_lock(&reset_lock);
	for(control=reset_controls;control;control=control->next)
		if(control->controller==controller)break;
	if(control){
		spinlock_unlock(&reset_lock);
		RET(EBUSY);
	}
	for(at=&reset_controllers;*at&&*at!=controller;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&reset_lock);
		RET(ENOENT);
	}
	*at=controller->next;
	controller->next=NULL;
	controller->registered=false;
	spinlock_unlock(&reset_lock);
	return 0;
}

static reset_control*reset_control_get_int(device*consumer,const char*name,unsigned requested_index,bool optional){
	of_phandle_args args;
	reset_controller*controller;
	reset_control*control;
	device*provider;
	fdt tree;
	int index,r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(requested_index>INT_MAX)EPRET(EOVERFLOW);
	index=(int)requested_index;
	if(name){
		tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		index=fdt_stringlist_search(tree,consumer->of.node,"reset-names",name);
		if(index<0){
			if(optional){
				errno=0;
				return NULL;
			}
			EPRET(ENOENT);
		}
	}
	r=of_parse_phandle_with_args(&consumer->of,"resets","#reset-cells",index,&args);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	if(unlikely(args.args_count!=1))EPRET(EINVAL);
	tree=of_node_get_fdt(&args.node);
	provider=device_find_by_node(tree,args.node.node);
	control=zalloc(sizeof(*control));
	if(unlikely(!control))EPRET(ENOMEM);
	spinlock_lock(&reset_lock);
	for(controller=reset_controllers;controller;controller=controller->next)
		if(
			controller->registered&&
			(
				(controller->of_node_valid&&controller->of_fdt==tree&&controller->of_node==args.node.node)||
				(!controller->of_node_valid&&controller->dev==provider)
			)
		)break;
	/*
	 * A UFS host publishes its PHY reset controller and consumes that PHY
	 * later in the same probe.  Once registered, such a controller is usable
	 * while its provider is still probing; all other provider states defer.
	 */
	if(
		!controller || !controller->dev || controller->dev->remove_pending ||
		(controller->dev->status!=DEVICE_STARTED&&controller->dev->status!=DEVICE_PROBING)
	)r=EPROBE_DEFER;
	else if(args.args[0]>=controller->count)r=ERANGE;
	else{
		r=0;
		control->controller=controller;
		control->consumer=consumer;
		control->id=args.args[0];
		control->next=reset_controls;
		reset_controls=control;
	}
	spinlock_unlock(&reset_lock);
	if(r){
		free(control);
		EPRET(r);
	}
	return control;
}

reset_control*reset_control_get(device*consumer,const char*name){
	return reset_control_get_int(consumer,name,0,false);
}

reset_control*reset_control_get_index(device*consumer,unsigned index){
	return reset_control_get_int(consumer,NULL,index,false);
}

reset_control*reset_control_get_optional(device*consumer,const char*name){
	return reset_control_get_int(consumer,name,0,true);
}

reset_control*reset_control_get_from_provider(device*consumer,device*provider,uint32_t id){
	reset_controller*controller;
	reset_control*control;
	int r=0;
	if(unlikely(!consumer||!provider))EPRET(EINVAL);
	control=zalloc(sizeof(*control));
	if(unlikely(!control))EPRET(ENOMEM);
	spinlock_lock(&reset_lock);
	for(controller=reset_controllers;controller;controller=controller->next)
		if(controller->registered&&controller->dev==provider)break;
	if(
		!controller || provider->remove_pending ||
		(provider->status!=DEVICE_STARTED&&provider->status!=DEVICE_PROBING)
	)r=EPROBE_DEFER;
	else if(id>=controller->count)r=ERANGE;
	else{
		control->controller=controller;
		control->consumer=consumer;
		control->id=id;
		control->next=reset_controls;
		reset_controls=control;
	}
	spinlock_unlock(&reset_lock);
	if(r){
		free(control);
		EPRET(r);
	}
	return control;
}

void reset_control_put(reset_control*control){
	reset_control**at;
	if(!control)return;
	spinlock_lock(&reset_lock);
	for(at=&reset_controls;*at&&*at!=control;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&reset_lock);
		return;
	}
	*at=control->next;
	control->next=NULL;
	spinlock_unlock(&reset_lock);
	free(control);
}

int reset_control_assert(reset_control*control){
	if(unlikely(!control||!control->controller||!control->controller->registered))RET(EINVAL);
	if(!control->controller->ops->assert_reset)RET(ENOTSUP);
	return control->controller->ops->assert_reset(control->controller,control->id);
}

int reset_control_deassert(reset_control*control){
	if(unlikely(!control||!control->controller||!control->controller->registered))RET(EINVAL);
	if(!control->controller->ops->deassert_reset)RET(ENOTSUP);
	return control->controller->ops->deassert_reset(control->controller,control->id);
}

int reset_control_status(reset_control*control){
	if(unlikely(!control||!control->controller||!control->controller->registered))RET(EINVAL);
	if(!control->controller->ops->status)RET(ENOTSUP);
	return control->controller->ops->status(control->controller,control->id);
}

int reset_control_reset(reset_control*control){
	int r;
	if(unlikely(!control||!control->controller||!control->controller->registered))RET(EINVAL);
	if(control->controller->ops->reset)
		return control->controller->ops->reset(control->controller,control->id);
	if((r=reset_control_assert(control))!=0)return r;
	mem_barrier();
	return reset_control_deassert(control);
}
