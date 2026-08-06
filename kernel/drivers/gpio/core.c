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
#include"gpio-internal.h"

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
	unsigned i;
	int r;
	if(unlikely(!chip||!chip->dev||!chip->ops||!chip->ngpio))return EINVAL;
	if(unlikely(!chip->ops->get||!chip->ops->set||
	   !chip->ops->direction_input||!chip->ops->direction_output))return EINVAL;
	if(unlikely(!(core=zalloc(sizeof(*core)))))return ENOMEM;
	if(unlikely(!(core->lines=zalloc(sizeof(*core->lines)*chip->ngpio)))){
		free(core);
		return ENOMEM;
	}
	spinlock_init(&core->lock);
	for(i=0;i<chip->ngpio;i++){
		r=chip->ops->get_direction?chip->ops->get_direction(chip,i):-1;
		core->lines[i].direction=r==GPIO_DIRECTION_INPUT||
			r==GPIO_DIRECTION_OUTPUT?r:-1;
	}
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
	if(unlikely((r=gpio_cdev_add(chip))!=0))goto rollback;
	if(unlikely((r=gpiochip_apply_hogs(chip))!=0)){
		gpio_cdev_remove(chip);
		goto rollback;
	}
	return 0;
	rollback:
	spinlock_lock(&gpio_lock);
	for(it=gpiochips;it&&it!=chip;it=it->next);
	if(it){
		gpio_chip**at=&gpiochips;
		while(*at&&*at!=chip)at=&(*at)->next;
		if(*at)*at=chip->next;
	}
	chip->next=NULL,chip->registered=false,chip->core_data=NULL;
	spinlock_unlock(&gpio_lock);
	free(core->lines),free(core);
	return r;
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
	if(unlikely((i=(unsigned)gpio_cdev_remove(chip))!=0)){
		spinlock_unlock(&core->lock);
		spinlock_unlock(&gpio_lock);
		return (int)i;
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
	if(chip->ops->of_xlate){
		unsigned offset=0,dt_flags=0;
		if((r=chip->ops->of_xlate(chip,args.args,(unsigned)args.args_count,
			&offset,&dt_flags))!=0)return r;
		flags=requested_flags|dt_flags;
		if(unlikely(!(*out=gpio_to_desc(chip,offset,flags))))return errno?:ENOMEM;
	}else{
		flags=requested_flags|(args.args_count>1?args.args[1]:0);
		if(unlikely(!(*out=gpio_to_desc(chip,args.args[0],flags))))return errno?:ENOMEM;
	}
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

static int gpiod_request_common(gpio_desc*desc,const char*label,bool notify_event){
	struct gpio_core_data*core;
	int direction=-1;
	bool reserved=false;
	int r=0;
	if(unlikely(!desc||!desc->chip||!(core=chip_core(desc->chip))))return EINVAL;
	spinlock_lock(&core->lock);
	if(desc->owns_request)r=EALREADY;
	else if(core->lines[desc->offset].requested)r=EBUSY;
	else{
		core->lines[desc->offset].requested=true;
		strlcpy(core->lines[desc->offset].label,label?:"",GPIO_LINE_LABEL_SIZE);
		core->lines[desc->offset].flags=desc->flags;
		desc->owns_request=true;
		reserved=true;
	}
	spinlock_unlock(&core->lock);
	if(!reserved)return r;
	if(desc->chip->ops->request&&
	   (r=desc->chip->ops->request(desc->chip,desc->offset))!=0)goto rollback;
	if(desc->chip->ops->get_direction)
		direction=desc->chip->ops->get_direction(desc->chip,desc->offset);
	spinlock_lock(&core->lock);
	if(desc->owns_request)core->lines[desc->offset].direction=direction;
	spinlock_unlock(&core->lock);
	if(notify_event)
		gpio_cdev_notify(desc->chip,desc->offset,GPIO_NOTIFY_REQUESTED);
	return 0;
	rollback:
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		core->lines[desc->offset].requested=false;
		core->lines[desc->offset].label[0]=0;
		core->lines[desc->offset].flags=0;
		desc->owns_request=false;
	}
	spinlock_unlock(&core->lock);
	return r;
}

int gpiod_request_nonotify(gpio_desc*desc,const char*label){
	return gpiod_request_common(desc,label,false);
}

int gpiod_request(gpio_desc*desc,const char*label){
	return gpiod_request_common(desc,label,true);
}

static bool gpiod_free_common(gpio_desc*desc){
	struct gpio_core_data*core;
	bool released=false;
	if(!desc||!desc->chip||!(core=chip_core(desc->chip)))return false;
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		desc->owns_request=false;
		released=true;
	}
	spinlock_unlock(&core->lock);
	if(released&&desc->chip->ops->free)
		desc->chip->ops->free(desc->chip,desc->offset);
	spinlock_lock(&core->lock);
	if(released){
		core->lines[desc->offset].requested=false;
		core->lines[desc->offset].label[0]=0;
		core->lines[desc->offset].flags=0;
		core->lines[desc->offset].cdev_flags=0;
		core->lines[desc->offset].debounce_us=0;
		core->lines[desc->offset].cdev_flags_valid=false;
	}
	spinlock_unlock(&core->lock);
	return released;

}

void gpiod_free_nonotify(gpio_desc*desc){
	(void)gpiod_free_common(desc);

}

void gpiod_free(gpio_desc*desc){
	if(gpiod_free_common(desc))
		gpio_cdev_notify(desc->chip,desc->offset,GPIO_NOTIFY_RELEASED);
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

static int gpiod_direction_input_common(gpio_desc*desc,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=check_desc(desc)))return r;
	if((r=desc->chip->ops->direction_input(desc->chip,desc->offset))!=0)return r;
	requested=desc->owns_request;
	if((core=chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].direction=GPIO_DIRECTION_INPUT;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_cdev_notify(desc->chip,desc->offset,GPIO_NOTIFY_CONFIG);
	return 0;
}

int gpiod_direction_input_nonotify(gpio_desc*desc){
	return gpiod_direction_input_common(desc,false);
}

int gpiod_direction_input(gpio_desc*desc){
	return gpiod_direction_input_common(desc,true);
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

static int gpiod_direction_output_common(gpio_desc*desc,bool value,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=check_desc(desc)))return r;
	if((r=set_physical(desc,logical_to_physical(desc,value),true))!=0)return r;
	requested=desc->owns_request;
	if((core=chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].direction=GPIO_DIRECTION_OUTPUT;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_cdev_notify(desc->chip,desc->offset,GPIO_NOTIFY_CONFIG);
	return 0;
}

int gpiod_direction_output_nonotify(gpio_desc*desc,bool value){
	return gpiod_direction_output_common(desc,value,false);
}

int gpiod_direction_output(gpio_desc*desc,bool value){
	return gpiod_direction_output_common(desc,value,true);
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

static int gpiod_set_config_common(gpio_desc*desc,unsigned flags,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=check_desc(desc)))return r;
	if(flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED)){
		if(!desc->chip->ops->set_config)return ENOTSUP;
		if((r=desc->chip->ops->set_config(desc->chip,desc->offset,flags)))return r;
	}
	desc->flags=flags;
	requested=desc->owns_request;
	if(requested&&(core=chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].flags=flags;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_cdev_notify(desc->chip,desc->offset,GPIO_NOTIFY_CONFIG);
	return 0;
}

int gpiod_set_config_nonotify(gpio_desc*desc,unsigned flags){
	return gpiod_set_config_common(desc,flags,false);
}

int gpiod_set_config(gpio_desc*desc,unsigned flags){
	return gpiod_set_config_common(desc,flags,true);
}

int gpio_line_snapshot(gpio_chip*chip,unsigned offset,struct gpio_line_snapshot*out){
	struct gpio_core_data*core;
	struct gpio_line_state*line;
	if(unlikely(!chip||!out||offset>=chip->ngpio||!(core=chip_core(chip))))return EINVAL;
	memzero(out,sizeof(*out));
	spinlock_lock(&core->lock);
	line=&core->lines[offset];
	out->requested=line->requested;
	out->flags=line->cdev_flags_valid?line->cdev_flags:line->flags;
	out->flags_are_v2=line->cdev_flags_valid;
	out->debounce_us=line->debounce_us;
	out->direction=line->direction;
	strlcpy(out->consumer,line->label,sizeof(out->consumer));
	spinlock_unlock(&core->lock);
	return 0;
}

int gpio_line_set_cdev_config(gpio_chip*chip,unsigned offset,uint64_t flags,
	uint32_t debounce_us){
	struct gpio_core_data*core;
	if(unlikely(!chip||offset>=chip->ngpio||!(core=chip_core(chip))))return EINVAL;
	spinlock_lock(&core->lock);
	if(!core->lines[offset].requested){
		spinlock_unlock(&core->lock);
		return ENODEV;
	}
	core->lines[offset].cdev_flags=flags;
	core->lines[offset].debounce_us=debounce_us;
	core->lines[offset].cdev_flags_valid=true;
	spinlock_unlock(&core->lock);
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
