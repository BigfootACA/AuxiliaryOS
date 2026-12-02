/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Pin control provider and consumer framework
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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pinctrl.h>

struct pinctrl_dev{
	const pinctrl_desc*desc;
	struct device*dev;
	void*driver_data;
	void*of_fdt;
	int of_node;
	pinctrl_dev*next;
	mutex lock;
	bool registered;
	bool of_node_valid;
};

static pinctrl_dev*pinctrl_devices;
static spinlock pinctrl_lock=spinlock_initiator;

void*pinctrl_get_drvdata(pinctrl_dev*pctldev){
	return pctldev?pctldev->driver_data:NULL;
}
struct device*pinctrl_get_device(pinctrl_dev*pctldev){
	return pctldev?pctldev->dev:NULL;
}

static pinctrl_dev*find_by_device_locked(struct device*dev){
	pinctrl_dev*p;
	for(p=pinctrl_devices;p;p=p->next)
		if(p->registered&&!p->of_node_valid&&p->dev==dev)return p;
	return NULL;
}

pinctrl_dev*pinctrl_find_by_device(struct device*dev){
	pinctrl_dev*p;
	if(unlikely(!dev)){
		errno=EINVAL;
		return NULL;
	}
	spinlock_lock(&pinctrl_lock);
	p=find_by_device_locked(dev);
	spinlock_unlock(&pinctrl_lock);
	if(!p)errno=EPROBE_DEFER;
	else errno=0;
	return p;
}

static pinctrl_dev*pinctrl_register_int(
	const pinctrl_desc*desc,struct device*dev,void*driver_data,of_node*node
){
	pinctrl_dev*p;
	if(unlikely(!desc||!desc->name||!*desc->name||!desc->ops||!dev))EPRET(EINVAL);
	if(desc->npins&&!desc->pins)EPRET(EINVAL);
	if(unlikely(!(p=zalloc(sizeof(*p)))))EPRET(ENOMEM);
	p->desc=desc,p->dev=dev,p->driver_data=driver_data;
	if(node){
		p->of_fdt=of_node_get_fdt(node),p->of_node=node->node;
		p->of_node_valid=true;
	}
	mutex_init(&p->lock,"pinctrl-provider");
	spinlock_lock(&pinctrl_lock);
	for(pinctrl_dev*it=pinctrl_devices;it;it=it->next){
		if(node||it->of_node_valid){
			if(node&&it->of_node_valid&&it->of_fdt==p->of_fdt&&it->of_node==p->of_node){
				spinlock_unlock(&pinctrl_lock);free(p);EPRET(EEXIST);
			}
		}else if(it->dev==dev){
			spinlock_unlock(&pinctrl_lock);free(p);EPRET(EEXIST);
		}
	}
	p->next=pinctrl_devices,pinctrl_devices=p,p->registered=true;
	spinlock_unlock(&pinctrl_lock);
	errno=0;
	return p;
}

pinctrl_dev*pinctrl_register(
	const pinctrl_desc*desc,struct device*dev,void*driver_data
){
	return pinctrl_register_int(desc,dev,driver_data,NULL);
}

pinctrl_dev*pinctrl_register_node(
	const pinctrl_desc*desc,struct device*dev,void*driver_data,of_node*node
){
	if(unlikely(!node||!of_node_get_fdt(node)))EPRET(EINVAL);
	return pinctrl_register_int(desc,dev,driver_data,node);
}

int pinctrl_unregister(pinctrl_dev*pctldev){
	pinctrl_dev**at;
	if(unlikely(!pctldev))return EINVAL;
	spinlock_lock(&pinctrl_lock);
	for(at=&pinctrl_devices;*at&&*at!=pctldev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&pinctrl_lock);
		return ENOENT;
	}
	*at=pctldev->next;
	pctldev->next=NULL,pctldev->registered=false;
	spinlock_unlock(&pinctrl_lock);
	free(pctldev);
	return 0;
}

static int find_group(pinctrl_dev*p,const char*name,unsigned*out){
	int count,i;
	const pinctrl_ops*ops=p->desc->ops;
	if(unlikely(!name||!out||!ops->get_groups_count||!ops->get_group_name))return ENOTSUP;
	if((count=ops->get_groups_count(p))<0)return count;
	for(i=0;i<count;i++){
		const char*n=ops->get_group_name(p,(unsigned)i);
		if(n&&strcmp(n,name)==0){
			*out=(unsigned)i;
			return 0;
		}
	}
	return ENOENT;
}

static int find_function(pinctrl_dev*p,const char*name,unsigned*out){
	int count,i;
	const pinctrl_ops*ops=p->desc->ops;
	if(unlikely(!name||!out||!ops->get_functions_count||!ops->get_function_name))return ENOTSUP;
	if((count=ops->get_functions_count(p))<0)return count;
	for(i=0;i<count;i++){
		const char*n=ops->get_function_name(p,(unsigned)i);
		if(n&&strcmp(n,name)==0){
			*out=(unsigned)i;
			return 0;
		}
	}
	return ENOENT;
}

int pinctrl_set_mux(pinctrl_dev*p,const char*function,const char*group){
	unsigned f,g;
	int r;
	if(unlikely(!p||!p->registered))return EINVAL;
	if(!p->desc->ops->set_mux)return ENOTSUP;
	if((r=find_function(p,function,&f))||(r=find_group(p,group,&g)))return r;
	if((r=mutex_lock(&p->lock))!=0)return r;
	r=p->desc->ops->set_mux(p,f,g);
	mutex_unlock(&p->lock);
	return r;
}

int pinctrl_pin_config_set(pinctrl_dev*p,unsigned pin,enum pin_config_param param,uint32_t argument){
	int r;
	if(unlikely(!p||!p->registered||pin>=p->desc->npins))return EINVAL;
	if(!p->desc->ops->pin_config_set)return ENOTSUP;
	if((r=mutex_lock(&p->lock))!=0)return r;
	r=p->desc->ops->pin_config_set(p,pin,param,argument);
	mutex_unlock(&p->lock);
	return r;
}

int pinctrl_group_config_set(pinctrl_dev*p,const char*group,enum pin_config_param param,uint32_t argument){
	const unsigned*pins;
	unsigned selector,n,i;
	int r;
	if(unlikely(!p||!p->registered))return EINVAL;
	if((r=find_group(p,group,&selector)))return r;
	if((r=mutex_lock(&p->lock))!=0)return r;
	if(p->desc->ops->group_config_set)
		r=p->desc->ops->group_config_set(p,selector,param,argument);
	else if(!p->desc->ops->get_group_pins||!p->desc->ops->pin_config_set)r=ENOTSUP;
	else if((r=p->desc->ops->get_group_pins(p,selector,&pins,&n))==0){
		for(i=0;i<n;i++)if((r=p->desc->ops->pin_config_set(p,pins[i],param,argument)))break;
	}
	mutex_unlock(&p->lock);
	return r;
}

int pinctrl_gpio_request(pinctrl_dev*p,unsigned pin){
	int r;
	if(unlikely(!p||!p->registered||pin>=p->desc->npins))return EINVAL;
	if(!p->desc->ops->gpio_request_enable)return 0;
	if((r=mutex_lock(&p->lock))!=0)return r;
	r=p->desc->ops->gpio_request_enable(p,pin);
	mutex_unlock(&p->lock);
	return r;
}

int pinctrl_gpio_direction(pinctrl_dev*p,unsigned pin,bool input){
	int r;
	if(unlikely(!p||!p->registered||pin>=p->desc->npins))return EINVAL;
	if(!p->desc->ops->gpio_set_direction)return 0;
	if((r=mutex_lock(&p->lock))!=0)return r;
	r=p->desc->ops->gpio_set_direction(p,pin,input);
	mutex_unlock(&p->lock);
	return r;
}

static int apply_config(pinctrl_dev*p,const char*group,enum pin_config_param param,uint32_t arg){
	return pinctrl_group_config_set(p,group,param,arg);
}

static int apply_group(pinctrl_dev*p,of_node*node,const char*group){
	char*function;
	uint32_t value;
	int r=0;
	function=of_read_string(node,"function",NULL);
	if(function){
		r=pinctrl_set_mux(p,function,group);
		free(function);
		if(r)return r;
	}
	if(of_count_u8(node,"bias-disable")>=0&&(r=apply_config(p,group,PIN_CONFIG_BIAS_DISABLE,0)))return r;
	if(of_count_u8(node,"bias-pull-up")>=0){
		if(of_read_u32(node,"bias-pull-up",&value))value=1;
		if((r=apply_config(p,group,PIN_CONFIG_BIAS_PULL_UP,value)))return r;
	}
	if(of_count_u8(node,"bias-pull-down")>=0){
		if(of_read_u32(node,"bias-pull-down",&value))value=1;
		if((r=apply_config(p,group,PIN_CONFIG_BIAS_PULL_DOWN,value)))return r;
	}
	if(of_count_u8(node,"bias-high-impedance")>=0&&(r=apply_config(p,group,PIN_CONFIG_BIAS_HIGH_IMPEDANCE,1)))return r;
	if(of_count_u8(node,"drive-push-pull")>=0&&(r=apply_config(p,group,PIN_CONFIG_DRIVE_PUSH_PULL,1)))return r;
	if(of_count_u8(node,"drive-open-drain")>=0&&(r=apply_config(p,group,PIN_CONFIG_DRIVE_OPEN_DRAIN,1)))return r;
	if(of_count_u8(node,"drive-open-source")>=0&&(r=apply_config(p,group,PIN_CONFIG_DRIVE_OPEN_SOURCE,1)))return r;
	if(!of_read_u32(node,"drive-strength",&value)&&(r=apply_config(p,group,PIN_CONFIG_DRIVE_STRENGTH,value)))return r;
	if(!of_read_u32(node,"slew-rate",&value)&&(r=apply_config(p,group,PIN_CONFIG_SLEW_RATE,value)))return r;
	if(of_count_u8(node,"input-enable")>=0&&(r=apply_config(p,group,PIN_CONFIG_INPUT_ENABLE,1)))return r;
	if(of_count_u8(node,"input-disable")>=0&&(r=apply_config(p,group,PIN_CONFIG_INPUT_DISABLE,0)))return r;
	if(of_count_u8(node,"output-enable")>=0&&(r=apply_config(p,group,PIN_CONFIG_OUTPUT_ENABLE,1)))return r;
	if(of_count_u8(node,"output-disable")>=0&&(r=apply_config(p,group,PIN_CONFIG_OUTPUT_DISABLE,0)))return r;
	if(!of_read_u32(node,"power-source",&value)&&(r=apply_config(p,group,PIN_CONFIG_POWER_SOURCE,value)))return r;
	if(of_count_u8(node,"output-high")>=0&&(r=apply_config(p,group,PIN_CONFIG_OUTPUT,1)))return r;
	if(of_count_u8(node,"output-low")>=0&&(r=apply_config(p,group,PIN_CONFIG_OUTPUT,0)))return r;
	return 0;
}

int pinctrl_apply_node(pinctrl_dev*p,of_node*node){
	char*group;
	int count,i,r;
	if(unlikely(!p||!p->registered||!node))return EINVAL;
	if(p->desc->ops->dt_node_apply){
		if((r=mutex_lock(&p->lock))!=0)return r;
		r=p->desc->ops->dt_node_apply(p,node);
		mutex_unlock(&p->lock);
		return r;
	}
	count=of_count_string(node,"groups");
	if(count<0){
		group=of_read_string(node,"group",NULL);
		if(!group)return EINVAL;
		r=apply_group(p,node,group);
		free(group);
		return r;
	}
	for(i=0;i<count;i++){
		if(!(group=of_read_string_index(node,"groups",i,NULL)))return EINVAL;
		r=apply_group(p,node,group);
		free(group);
		if(r)return r;
	}
	return 0;
}

static pinctrl_dev*find_provider_for_node(of_node*node){
	pinctrl_dev*p;
	fdt tree;
	int current;
	if(unlikely(!node||!(tree=of_node_get_fdt(node))))return NULL;
	spinlock_lock(&pinctrl_lock);
	for(p=pinctrl_devices;p;p=p->next){
		int provider_node;
		void*provider_fdt;
		if(!p->registered)continue;
		provider_fdt=p->of_node_valid?p->of_fdt:of_node_get_fdt(&p->dev->of);
		provider_node=p->of_node_valid?p->of_node:p->dev->of.node;
		if(provider_fdt!=tree)continue;
		current=node->node;
		while(current>=0){
			if(current==provider_node){
				spinlock_unlock(&pinctrl_lock);
				return p;
			}
			current=fdt_parent_offset(tree,current);
		}
	}
	spinlock_unlock(&pinctrl_lock);
	return NULL;
}

int pinctrl_select_state_from_node(struct device*consumer,of_node*node,const char*name){
	char prop[32];
	of_phandle_args args;
	pinctrl_dev*p;
	int index,count,i,r;
	fdt tree;
	if(unlikely(!consumer||!node||!name||!*name))return EINVAL;
	if(!(tree=of_node_get_fdt(node)))return ENODEV;
	index=fdt_stringlist_search(tree,node->node,"pinctrl-names",name);
	if(index<0){
		if(strcmp(name,"default")!=0)return ENOENT;
		/*
		 * As Linux: a node that names its states but none "default" has no
		 * default state; only an unnamed pinctrl-0 serves as one.
		 */
		if(fdt_getprop(tree,node->node,"pinctrl-names",NULL))return ENOENT;
		index=0;
	}
	if(snprintf(prop,sizeof(prop),"pinctrl-%d",index)>=(int)sizeof(prop))return ERANGE;
	count=of_count_u32(node,prop);
	if(count<0)return count== -FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	for(i=0;i<count;i++){
		if((r=of_parse_phandle_with_fixed_args(node,prop,0,i,&args)))return r;
		if(!(p=find_provider_for_node(&args.node))){
			device_defer_supplier(consumer,&args.node,"pinctrl");
			return EPROBE_DEFER;
		}
		if((r=pinctrl_apply_node(p,&args.node)))return r;
	}
	return 0;
}

int pinctrl_select_state(struct device*consumer,const char*name){
	return pinctrl_select_state_from_node(consumer,consumer?&consumer->of:NULL,name);
}

int pinctrl_apply_default(struct device*consumer){
	int r=pinctrl_select_state(consumer,"default");
	return r==ENOENT?0:r;
}
