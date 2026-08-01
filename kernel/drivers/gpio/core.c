/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * GPIO controller and descriptor framework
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
#include<kernel/driver.h>
#include<kernel/gpio.h>

struct gpio_line_state{
	const char*label;
	unsigned users;
	bool requested;
};

struct gpio_core_data{
	spinlock lock;
	struct gpio_line_state*lines;
};

struct gpio_desc{
	gpio_chip*chip;
	struct device*consumer;
	unsigned offset;
	unsigned flags;
	bool owns_request;
};

static gpio_chip*gpiochips;
static spinlock gpio_lock=spinlock_initiator;
static int next_base;

static struct gpio_core_data*chip_core(gpio_chip*chip){
	return chip?(struct gpio_core_data*)chip->core_data:NULL;
}

void*gpiochip_get_data(gpio_chip*chip){return chip?chip->driver_data:NULL;}

static gpio_chip*find_chip_by_device_locked(struct device*dev){
	gpio_chip*chip;
	for(chip=gpiochips;chip;chip=chip->next)
		if(chip->registered&&chip->dev==dev)return chip;
	return NULL;
}

gpio_chip*gpiochip_find_by_device(struct device*dev){
	gpio_chip*chip;
	if(unlikely(!dev)){errno=EINVAL;return NULL;}
	spinlock_lock(&gpio_lock);
	chip=find_chip_by_device_locked(dev);
	spinlock_unlock(&gpio_lock);
	if(!chip)errno=EPROBE_DEFER;
	else errno=0;
	return chip;
}

int gpiochip_add(gpio_chip*chip){
	gpio_chip*it;
	struct gpio_core_data*core;
	if(unlikely(!chip||!chip->dev||!chip->ops||!chip->ngpio))return EINVAL;
	if(unlikely(!chip->ops->get||!chip->ops->set||
	   !chip->ops->direction_input||!chip->ops->direction_output))return EINVAL;
	if(unlikely(!(core=zalloc(sizeof(*core)))))return ENOMEM;
	if(unlikely(!(core->lines=zalloc(sizeof(*core->lines)*chip->ngpio)))){
		free(core);
		return ENOMEM;
	}
	spinlock_init(&core->lock);
	spinlock_lock(&gpio_lock);
	if(chip->registered||find_chip_by_device_locked(chip->dev)){
		spinlock_unlock(&gpio_lock);
		free(core->lines),free(core);
		return EEXIST;
	}
	for(it=gpiochips;it;it=it->next)
		if(it==chip||(chip->label&&it->label&&strcmp(chip->label,it->label)==0))break;
	if(it){
		spinlock_unlock(&gpio_lock);
		free(core->lines),free(core);
		return EEXIST;
	}
	if(chip->base<0)chip->base=next_base;
	for(it=gpiochips;it;it=it->next)
		if(chip->base<(int)(it->base+it->ngpio)&&it->base<(int)(chip->base+chip->ngpio))break;
	if(it){
		spinlock_unlock(&gpio_lock);
		free(core->lines),free(core);
		return EEXIST;
	}
	if(chip->base>INT_MAX-(int)chip->ngpio){
		spinlock_unlock(&gpio_lock);
		free(core->lines),free(core);
		return ERANGE;
	}
	if(chip->base+(int)chip->ngpio>next_base)next_base=chip->base+(int)chip->ngpio;
	chip->core_data=core;
	chip->next=gpiochips;
	gpiochips=chip;
	chip->registered=true;
	spinlock_unlock(&gpio_lock);
	return gpiochip_apply_hogs(chip);
}

int gpiochip_remove(gpio_chip*chip){
	gpio_chip**at;
	struct gpio_core_data*core;
	unsigned i;
	if(unlikely(!chip))return EINVAL;
	spinlock_lock(&gpio_lock);
	for(at=&gpiochips;*at&&*at!=chip;at=&(*at)->next);
	if(!*at){spinlock_unlock(&gpio_lock);return ENOENT;}
	core=chip_core(chip);
	spinlock_lock(&core->lock);
	for(i=0;i<chip->ngpio;i++)if(core->lines[i].requested||core->lines[i].users)break;
	if(i<chip->ngpio){
		spinlock_unlock(&core->lock);
		spinlock_unlock(&gpio_lock);
		return EBUSY;
	}
	*at=chip->next;
	chip->next=NULL,chip->registered=false,chip->core_data=NULL;
	spinlock_unlock(&core->lock);
	spinlock_unlock(&gpio_lock);
	free(core->lines),free(core);
	return 0;
}

gpio_desc*gpio_to_desc(gpio_chip*chip,unsigned offset,unsigned flags){
	gpio_desc*desc;
	struct gpio_core_data*core;
	if(unlikely(!chip||!chip->registered||offset>=chip->ngpio))EPRET(EINVAL);
	if(unlikely(!(desc=zalloc(sizeof(*desc)))))EPRET(ENOMEM);
	desc->chip=chip,desc->offset=offset,desc->flags=flags;
	core=chip_core(chip);
	spinlock_lock(&core->lock);
	core->lines[offset].users++;
	spinlock_unlock(&core->lock);
	errno=0;
	return desc;
}

static int lookup_desc(struct device*consumer,const char*id,unsigned index,
	unsigned requested_flags,gpio_desc**out){
	char prop[128];
	of_phandle_args args;
	struct device*provider;
	gpio_chip*chip;
	unsigned flags;
	int r;
	if(unlikely(!consumer||!out))return EINVAL;
	if(id&&*id){
		if(snprintf(prop,sizeof(prop),"%s-gpios",id)>=(int)sizeof(prop))return ENAMETOOLONG;
	}else strlcpy(prop,"gpios",sizeof(prop));
	r=of_parse_phandle_with_args(&consumer->of,prop,"#gpio-cells",(int)index,&args);
	if(r)return r;
	if(unlikely(args.args_count<1))return EINVAL;
	provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider||provider->status!=DEVICE_STARTED)return EPROBE_DEFER;
	if(!(chip=gpiochip_find_by_device(provider)))return errno==EINVAL?EINVAL:EPROBE_DEFER;
	flags=requested_flags|(args.args_count>1?args.args[1]:0);
	if(unlikely(!(*out=gpio_to_desc(chip,args.args[0],flags))))return errno?:ENOMEM;
	(*out)->consumer=consumer;
	return 0;
}

static gpio_desc*get_common(struct device*consumer,const char*id,unsigned index,
	unsigned flags,bool optional){
	gpio_desc*desc=NULL;
	int r=lookup_desc(consumer,id,index,flags,&desc);
	if(r){
		if(optional&&r==ENOENT)errno=ENODEV;
		else errno=r;
		return NULL;
	}
	errno=0;
	return desc;
}

gpio_desc*gpiod_get_index(struct device*consumer,const char*id,unsigned index,unsigned flags){
	return get_common(consumer,id,index,flags,false);
}

gpio_desc*gpiod_get(struct device*consumer,const char*id,unsigned flags){
	return get_common(consumer,id,0,flags,false);
}

gpio_desc*gpiod_get_index_optional(struct device*consumer,const char*id,unsigned index,unsigned flags){
	return get_common(consumer,id,index,flags,true);
}

gpio_desc*gpiod_get_optional(struct device*consumer,const char*id,unsigned flags){
	return get_common(consumer,id,0,flags,true);
}

void gpiod_put(gpio_desc*desc){
	struct gpio_core_data*core;
	if(!desc)return;
	gpiod_free(desc);
	core=chip_core(desc->chip);
	if(core){
		spinlock_lock(&core->lock);
		if(core->lines[desc->offset].users)core->lines[desc->offset].users--;
		spinlock_unlock(&core->lock);
	}
	free(desc);
}

int gpiod_request(gpio_desc*desc,const char*label){
	struct gpio_core_data*core;
	int r=0;
	if(unlikely(!desc||!desc->chip||!(core=chip_core(desc->chip))))return EINVAL;
	spinlock_lock(&core->lock);
	if(desc->owns_request)r=EALREADY;
	else if(core->lines[desc->offset].requested)r=EBUSY;
	else if(desc->chip->ops->request&&(r=desc->chip->ops->request(desc->chip,desc->offset))!=0);
	else{
		core->lines[desc->offset].requested=true;
		core->lines[desc->offset].label=label;
		desc->owns_request=true;
	}
	spinlock_unlock(&core->lock);
	return r;
}

void gpiod_free(gpio_desc*desc){
	struct gpio_core_data*core;
	if(!desc||!desc->chip||!(core=chip_core(desc->chip)))return;
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		if(desc->chip->ops->free)desc->chip->ops->free(desc->chip,desc->offset);
		core->lines[desc->offset].requested=false;
		core->lines[desc->offset].label=NULL;
		desc->owns_request=false;
	}
	spinlock_unlock(&core->lock);
}

static int check_desc(gpio_desc*desc){
	if(unlikely(!desc||!desc->chip||!desc->chip->registered||desc->offset>=desc->chip->ngpio))return EINVAL;
	return 0;
}

int gpiod_get_direction(gpio_desc*desc){
	int r;
	if((r=check_desc(desc)))return r;
	if(!desc->chip->ops->get_direction)return ENOTSUP;
	return desc->chip->ops->get_direction(desc->chip,desc->offset);
}

int gpiod_direction_input(gpio_desc*desc){
	int r;
	if((r=check_desc(desc)))return r;
	return desc->chip->ops->direction_input(desc->chip,desc->offset);
}

static bool logical_to_physical(gpio_desc*desc,bool value){
	return value^!!(desc->flags&GPIO_ACTIVE_LOW);
}

static int set_physical(gpio_desc*desc,bool value,bool direction){
	gpio_chip*chip=desc->chip;
	if(desc->flags&GPIO_SINGLE_ENDED){
		if((desc->flags&GPIO_OPEN_DRAIN)==GPIO_OPEN_DRAIN){
			if(value)return chip->ops->direction_input(chip,desc->offset);
			return chip->ops->direction_output(chip,desc->offset,false);
		}
		if(!value)return chip->ops->direction_input(chip,desc->offset);
		return chip->ops->direction_output(chip,desc->offset,true);
	}
	return direction?chip->ops->direction_output(chip,desc->offset,value):
		chip->ops->set(chip,desc->offset,value);
}

int gpiod_direction_output(gpio_desc*desc,bool value){
	int r;
	if((r=check_desc(desc)))return r;
	return set_physical(desc,logical_to_physical(desc,value),true);
}

int gpiod_get_value(gpio_desc*desc){
	int r;
	if((r=check_desc(desc)))return r;
	r=desc->chip->ops->get(desc->chip,desc->offset);
	if(r<0)return EIO;
	if(r>1)return r;
	return (!!r)^!!(desc->flags&GPIO_ACTIVE_LOW);
}

int gpiod_set_value(gpio_desc*desc,bool value){
	int r;
	if((r=check_desc(desc)))return r;
	return set_physical(desc,logical_to_physical(desc,value),false);
}

int gpiod_set_config(gpio_desc*desc,unsigned flags){
	int r;
	if((r=check_desc(desc)))return r;
	if(desc->chip->ops->set_config&&(r=desc->chip->ops->set_config(desc->chip,desc->offset,flags)))return r;
	if((flags&(GPIO_PULL_UP|GPIO_PULL_DOWN))&&!desc->chip->ops->set_config)return ENOTSUP;
	desc->flags=flags;
	return 0;
}

unsigned gpiod_get_offset(gpio_desc*desc){return desc?desc->offset:UINT_MAX;}
unsigned gpiod_get_flags(gpio_desc*desc){return desc?desc->flags:0;}
gpio_chip*gpiod_get_chip(gpio_desc*desc){return desc?desc->chip:NULL;}

static int apply_hog(gpio_chip*chip,fdt tree,int node){
	const fdt32_t*gpios;
	gpio_desc*desc;
	const char*name;
	int len,r;
	unsigned offset,flags=0;
	gpios=fdt_getprop(tree,node,"gpios",&len);
	if(!gpios||len<(int)sizeof(*gpios))return EINVAL;
	offset=fdt32_to_cpu(gpios[0]);
	if(len>=(int)(2*sizeof(*gpios)))flags=fdt32_to_cpu(gpios[1]);
	if(!(desc=gpio_to_desc(chip,offset,flags)))return errno?:EINVAL;
	name=fdt_getprop(tree,node,"line-name",NULL);
	if((r=gpiod_request(desc,name?:"gpio-hog")))goto done;
	if(fdt_getprop(tree,node,"input",NULL))r=gpiod_direction_input(desc);
	else if(fdt_getprop(tree,node,"output-high",NULL))r=gpiod_direction_output(desc,true);
	else if(fdt_getprop(tree,node,"output-low",NULL))r=gpiod_direction_output(desc,false);
	else r=EINVAL;
	if(!r){
		desc->owns_request=false;
		free(desc);
		return 0;
	}
	done:gpiod_put(desc);
	return r;
}

int gpiochip_apply_hogs(gpio_chip*chip){
	fdt tree;
	int node,r;
	if(unlikely(!chip||!chip->dev))return EINVAL;
	if(!(tree=of_node_get_fdt(&chip->dev->of)))return 0;
	if((node=fdt_first_subnode(tree,chip->dev->of.node))<0)return 0;
	do{
		if(!fdt_getprop(tree,node,"gpio-hog",NULL))continue;
		if((r=apply_hog(chip,tree,node)))return r;
	}while((node=fdt_next_subnode(tree,node))>=0);
	return 0;
}
