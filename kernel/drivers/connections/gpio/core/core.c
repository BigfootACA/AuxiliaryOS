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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include"../gpio-internal.h"

static gpio_chip*gpiochips;
static spinlock gpio_lock=spinlock_initiator;
static int next_base;

struct gpio_core_data*gpio_chip_core(gpio_chip*chip){
	return chip?(struct gpio_core_data*)chip->core_data:NULL;
}

void*gpiochip_get_data(gpio_chip*chip){
	return chip?chip->driver_data:NULL;
}

int gpio_line_name(gpio_chip*chip,unsigned offset,char*name,size_t size){
	const char*raw;
	char*found;
	int length;
	if(!chip||!name||!size||offset>=chip->ngpio)return EINVAL;
	name[0]=0;
	if(chip->of_node_valid){
		raw=fdt_stringlist_get(chip->of_fdt,chip->of_node,
			"gpio-line-names",(int)offset,&length);
		if(raw&&length>0)
			strlcpy(name,raw,MIN((size_t)length+1,size));
	}else if(chip->dev){
		found=of_read_string_index(&chip->dev->of,"gpio-line-names",
			(int)offset,NULL);
		if(found){
			strlcpy(name,found,size);
			free(found);
		}
	}
	return 0;
}

bool gpiochip_is_ready(gpio_chip *chip)
{
	struct gpio_core_data *core = gpio_chip_core(chip);
	device *dev = chip ? chip->dev : NULL;

	if (!chip || !chip->registered || !core)
		return false;
	if (__atomic_load_n(&core->draining, __ATOMIC_ACQUIRE))
		return false;
	if (!core->staged)
		return true;
	return __atomic_load_n(&core->publish_requested, __ATOMIC_ACQUIRE) &&
		dev &&
		dev->status == DEVICE_STARTED && !dev->remove_pending &&
		!dev->unregistering && !dev->remove_running;
}

static gpio_chip*find_chip_by_device_locked(struct device*dev){
	gpio_chip*chip;
	for(chip=gpiochips;chip;chip=chip->next)
		if (gpiochip_is_ready(chip) && !chip->of_node_valid && chip->dev == dev)
			return chip;
	return NULL;
}

static gpio_chip*find_chip_by_node_locked(fdt tree,int node){
	gpio_chip*chip;
	for(chip=gpiochips;chip;chip=chip->next)if(
		gpiochip_is_ready(chip) && chip->of_node_valid &&
		chip->of_fdt==tree&&chip->of_node==node
	)return chip;
	return NULL;
}

static bool same_provider(gpio_chip*a,gpio_chip*b){
	if(a->of_node_valid||b->of_node_valid)
		return a->of_node_valid&&b->of_node_valid&&a->of_fdt==b->of_fdt&&a->of_node==b->of_node;
	return a->dev==b->dev;
}

gpio_chip*gpiochip_find_by_device(struct device*dev){
	gpio_chip*chip;
	if(unlikely(!dev)){
		errno=EINVAL;
		return NULL;
	}
	spinlock_lock(&gpio_lock);
	chip=find_chip_by_device_locked(dev);
	spinlock_unlock(&gpio_lock);
	if(!chip)errno=EPROBE_DEFER;
	else errno=0;
	return chip;
}

void gpio_line_bus_hold(gpio_chip*chip,unsigned offset,bool hold){
	struct gpio_core_data*core=gpio_chip_core(chip);
	if(!core||offset>=chip->ngpio)return;
	spinlock_lock(&core->lock);
	if(hold)core->lines[offset].bus_users++;
	else if(core->lines[offset].bus_users)core->lines[offset].bus_users--;
	spinlock_unlock(&core->lock);
}

static int gpiochip_add_common(gpio_chip *chip, bool staged)
{
	gpio_chip*it;
	struct gpio_core_data*core;
	int r;
	if(unlikely(!chip||!chip->dev||!chip->ops||!chip->ngpio))return EINVAL;
	if(
		unlikely(
			!chip->ops->get||!chip->ops->set||
			!chip->ops->direction_input||!chip->ops->direction_output
		)
	)return EINVAL;
	if(unlikely(!(core=zalloc(sizeof(*core)))))return ENOMEM;
	core->staged = staged;
	if(unlikely(!(core->lines=zalloc(sizeof(*core->lines)*chip->ngpio)))){
		free(core);
		return ENOMEM;
	}
	spinlock_init(&core->lock);
	for(unsigned i=0;i<chip->ngpio;i++)core->lines[i].direction=-1;
	spinlock_lock(&gpio_lock);
	for(it=gpiochips;it&&!same_provider(it,chip);it=it->next);
	if(chip->registered||it){
		spinlock_unlock(&gpio_lock);
		free(core->lines);
		free(core);
		return EEXIST;
	}
	for(it=gpiochips;it;it=it->next)
		if(it==chip||(chip->label&&it->label&&strcmp(chip->label,it->label)==0))break;
	if(it){
		spinlock_unlock(&gpio_lock);
		free(core->lines);
		free(core);
		return EEXIST;
	}
	if(chip->base<0)chip->base=next_base;
	for(it=gpiochips;it;it=it->next)
		if(chip->base<(int)(it->base+it->ngpio)&&it->base<(int)(chip->base+chip->ngpio))break;
	if(it){
		spinlock_unlock(&gpio_lock);
		free(core->lines);
		free(core);
		return EEXIST;
	}
	if(chip->base>INT_MAX-(int)chip->ngpio){
		spinlock_unlock(&gpio_lock);
		free(core->lines);
		free(core);
		return ERANGE;
	}
	if(chip->base+(int)chip->ngpio>next_base)next_base=chip->base+(int)chip->ngpio;
	chip->core_data=core;
	chip->next=gpiochips;
	gpiochips=chip;
	chip->registered=true;
	spinlock_unlock(&gpio_lock);
	if(unlikely((r=gpio_cdev_add(chip))!=0))goto rollback;
	if (!staged) {
		r = gpiochip_apply_hogs(chip);
		if (!r) r = gpio_bus_publish(chip);
		if (unlikely(r)) {
			gpio_bus_remove(chip);
			gpio_cdev_remove(chip);
			goto rollback;
		}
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
	chip->next=NULL;
	chip->registered=false;
	chip->core_data=NULL;
	spinlock_unlock(&gpio_lock);
	free(core->lines);
	free(core);
	return r;
}

int gpiochip_add(gpio_chip *chip)
{
	return gpiochip_add_common(chip, false);
}

int gpiochip_prepare(gpio_chip *chip)
{
	fdt tree;
	int parent, node;

	if (!chip || !chip->dev || !chip->dev->driver ||
	    device_find_by_id(chip->dev->id) != chip->dev)
		return EINVAL;
	tree = chip->of_node_valid ? chip->of_fdt : of_node_get_fdt(&chip->dev->of);
	parent = chip->of_node_valid ? chip->of_node : chip->dev->of.node;
	if (chip->of_node_valid && !tree)
		return EINVAL;
	if (tree) {
		if (fdt_check_header(tree) || !fdt_get_name(tree, parent, NULL))
			return EINVAL;
		/* Staged providers need managed hog ownership before supporting hogs. */
		fdt_for_each_subnode(node, tree, parent)
			if (fdt_getprop(tree, node, "gpio-hog", NULL))
				return ENOTSUP;
	}
	return gpiochip_add_common(chip, true);
}

int gpiochip_publish(gpio_chip *chip)
{
	struct gpio_core_data *core;
	int r = 0;

	if (!chip || !chip->dev)
		return EINVAL;
	spinlock_lock(&gpio_lock);
	core = gpio_chip_core(chip);
	if (!chip->registered || !core || !core->staged)
		r = EINVAL;
	else if (core->draining || chip->dev->remove_pending ||
		 chip->dev->unregistering || chip->dev->remove_running ||
		 (chip->dev->status != DEVICE_PROBING &&
		  chip->dev->status != DEVICE_STARTED))
		r = EBUSY;
	else
		__atomic_store_n(&core->publish_requested, true, __ATOMIC_RELEASE);
	spinlock_unlock(&gpio_lock);
	if(!r&&(r=gpio_bus_publish(chip))){
		spinlock_lock(&gpio_lock);
		if(chip->registered&&gpio_chip_core(chip)==core)
			__atomic_store_n(&core->publish_requested,false,
				__ATOMIC_RELEASE);
		spinlock_unlock(&gpio_lock);
	}
	return r;
}

int gpiochip_unpublish(gpio_chip *chip)
{
	struct gpio_core_data *core;
	int r = 0;

	spinlock_lock(&gpio_lock);
	core = gpio_chip_core(chip);
	if (!chip || !chip->registered || !core || !core->staged)
		r = EINVAL;
	else
		__atomic_store_n(&core->draining, true, __ATOMIC_RELEASE);
	spinlock_unlock(&gpio_lock);
	return r;
}

int gpiochip_remove(gpio_chip*chip){
	gpio_chip**at;
	struct gpio_core_data*core;
	unsigned i;
	bool was_draining;
	if(unlikely(!chip))return EINVAL;
	spinlock_lock(&gpio_lock);
	for(at=&gpiochips;*at&&*at!=chip;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&gpio_lock);
		return ENOENT;
	}
	core=gpio_chip_core(chip);
	spinlock_lock(&core->lock);
	if(core->removing){
		spinlock_unlock(&core->lock);
		spinlock_unlock(&gpio_lock);
		return EBUSY;
	}
	/* Bus sessions release their leases below; every other user pins the chip. */
	for(i=0;i<chip->ngpio;i++)if(core->lines[i].users>core->lines[i].bus_users)break;
	if(i<chip->ngpio){
		spinlock_unlock(&core->lock);
		spinlock_unlock(&gpio_lock);
		return EBUSY;
	}
	was_draining=__atomic_load_n(&core->draining,__ATOMIC_ACQUIRE);
	core->removing=true;
	__atomic_store_n(&core->draining,true,__ATOMIC_RELEASE);
	if((i=(unsigned)gpio_cdev_can_remove(chip))!=0){
		core->removing=false;
		__atomic_store_n(&core->draining,was_draining,__ATOMIC_RELEASE);
		spinlock_unlock(&core->lock);
		spinlock_unlock(&gpio_lock);
		return (int)i;
	}
	spinlock_unlock(&core->lock);
	spinlock_unlock(&gpio_lock);
	if((i=(unsigned)gpio_cdev_remove(chip))!=0){
		spinlock_lock(&core->lock);
		core->removing=false;
		__atomic_store_n(&core->draining,was_draining,__ATOMIC_RELEASE);
		spinlock_unlock(&core->lock);
		return (int)i;
	}
	gpio_bus_remove(chip);
	spinlock_lock(&gpio_lock);
	for(at=&gpiochips;*at&&*at!=chip;at=&(*at)->next);
	if(*at)*at=chip->next;
	chip->next=NULL;
	chip->registered=false;
	chip->core_data=NULL;
	spinlock_unlock(&gpio_lock);
	free(core->lines);
	free(core);
	return 0;
}

gpio_desc*gpio_to_desc(gpio_chip*chip,unsigned offset,unsigned flags){
	gpio_desc*desc;
	struct gpio_core_data*core;
	if (unlikely(!chip || offset >= chip->ngpio))
		EPRET(EINVAL);
	if(unlikely(!(desc=zalloc(sizeof(*desc)))))EPRET(ENOMEM);
	spinlock_lock(&gpio_lock);
	if (!chip->registered) {
		spinlock_unlock(&gpio_lock);
		free(desc);
		EPRET(EINVAL);
	}
	if (!gpiochip_is_ready(chip)) {
		spinlock_unlock(&gpio_lock);
		free(desc);
		EPRET(EPROBE_DEFER);
	}
	desc->chip=chip;
	desc->offset=offset;
	desc->flags=flags;
	core=gpio_chip_core(chip);
	spinlock_lock(&core->lock);
	core->lines[offset].users++;
	spinlock_unlock(&core->lock);
	spinlock_unlock(&gpio_lock);
	errno=0;
	return desc;
}

static int lookup_desc(
	struct device*consumer,of_node*node,const char*id,unsigned index,
	unsigned requested_flags,gpio_desc**out
){
	char prop[128];
	of_phandle_args args;
	struct device*provider;
	gpio_chip*chip;
	fdt tree;
	unsigned flags;
	int r;
	if(unlikely(!consumer||!node||!out))return EINVAL;
	if(id&&*id){
		if(snprintf(prop,sizeof(prop),"%s-gpios",id)>=(int)sizeof(prop))return ENAMETOOLONG;
	}else strlcpy(prop,"gpios",sizeof(prop));
	r=of_parse_phandle_with_args(node,prop,"#gpio-cells",(int)index,&args);
	/* Several long-standing bindings, including regulator-fixed, used the
	 * singular legacy property before the GPIO descriptor convention settled
	 * on "gpios".  Downstream Qualcomm bindings also use named singular forms
	 * such as "qcom,platform-reset-gpio". */
	if(r==ENOENT){
		if(id&&*id){
			if(snprintf(prop,sizeof(prop),"%s-gpio",id)>=(int)sizeof(prop))return ENAMETOOLONG;
		}else strlcpy(prop,"gpio",sizeof(prop));
		r=of_parse_phandle_with_args(
			node,prop,"#gpio-cells",(int)index,&args
		);
	}
	if(r==ENOENT&&id&&*id){
		if(strlcpy(prop,id,sizeof(prop))>=sizeof(prop))return ENAMETOOLONG;
		r=of_parse_phandle_with_args(
			node,prop,"#gpio-cells",(int)index,&args
		);
	}
	if(r)return r;
	if(unlikely(args.args_count<1))return EINVAL;
	tree=of_node_get_fdt(&args.node);
	provider=device_find_by_node(tree,args.node.node);
	spinlock_lock(&gpio_lock);
	chip=find_chip_by_node_locked(tree,args.node.node);
	if(!chip&&provider&&provider->status==DEVICE_STARTED)
		chip=find_chip_by_device_locked(provider);
	spinlock_unlock(&gpio_lock);
	if(!chip||chip->dev->status!=DEVICE_STARTED){
		device_defer_supplier(consumer,&args.node,"gpios");
		return EPROBE_DEFER;
	}
	if(chip->ops->of_xlate){
		unsigned offset=0;
		unsigned dt_flags=0;
		r=chip->ops->of_xlate(
			chip,args.args,(unsigned)args.args_count,&offset,&dt_flags
		);
		if(r)return r;
		flags=requested_flags|dt_flags;
		if(unlikely(!(*out=gpio_to_desc(chip,offset,flags))))return errno?:ENOMEM;
	}else{
		flags=requested_flags|(args.args_count>1?args.args[1]:0);
		if(unlikely(!(*out=gpio_to_desc(chip,args.args[0],flags))))return errno?:ENOMEM;
	}
	(*out)->consumer=consumer;
	return 0;
}

static gpio_desc*get_common(
	struct device*consumer,of_node*node,const char*id,unsigned index,
	unsigned flags,bool optional
){
	gpio_desc*desc=NULL;
	int r=lookup_desc(consumer,node,id,index,flags,&desc);
	if(r){
		if(optional&&r==ENOENT)errno=ENODEV;
		else errno=r;
		return NULL;
	}
	errno=0;
	return desc;
}

gpio_desc*gpiod_get_index(struct device*consumer,const char*id,unsigned index,unsigned flags){
	return get_common(consumer,consumer?&consumer->of:NULL,id,index,flags,false);
}

gpio_desc*gpiod_get(struct device*consumer,const char*id,unsigned flags){
	return get_common(consumer,consumer?&consumer->of:NULL,id,0,flags,false);
}

gpio_desc*gpiod_get_index_optional(struct device*consumer,const char*id,unsigned index,unsigned flags){
	return get_common(consumer,consumer?&consumer->of:NULL,id,index,flags,true);
}

gpio_desc*gpiod_get_optional(struct device*consumer,const char*id,unsigned flags){
	return get_common(consumer,consumer?&consumer->of:NULL,id,0,flags,true);
}

gpio_desc*gpiod_get_index_from_node(struct device*consumer,of_node*node,const char*id,unsigned index,unsigned flags){
	return get_common(consumer,node,id,index,flags,false);
}

gpio_desc*gpiod_get_from_node(struct device*consumer,of_node*node,const char*id,unsigned flags){
	return get_common(consumer,node,id,0,flags,false);
}

gpio_desc*gpiod_get_index_optional_from_node(
	struct device*consumer,of_node*node,const char*id,unsigned index,unsigned flags
){
	return get_common(consumer,node,id,index,flags,true);
}

gpio_desc*gpiod_get_optional_from_node(struct device*consumer,of_node*node,const char*id,unsigned flags){
	return get_common(consumer,node,id,0,flags,true);
}

void gpiod_put(gpio_desc*desc){
	struct gpio_core_data*core;
	if(!desc)return;
	gpiod_free(desc);
	core=gpio_chip_core(desc->chip);
	if(core){
		spinlock_lock(&core->lock);
		if(core->lines[desc->offset].users)core->lines[desc->offset].users--;
		spinlock_unlock(&core->lock);
	}
	free(desc);
}

static int gpiod_request_common(gpio_desc*desc,const char*label,bool notify_event,bool shared){
	struct gpio_core_data*core;
	struct gpio_line_state*line;
	int direction=-1;
	bool first=false;
	int r=0;
	if(unlikely(!desc||!desc->chip||!(core=gpio_chip_core(desc->chip))))return EINVAL;
	if (!gpiochip_is_ready(desc->chip))
		return EPROBE_DEFER;
	spinlock_lock(&core->lock);
	if(!gpiochip_is_ready(desc->chip)){
		spinlock_unlock(&core->lock);
		return EPROBE_DEFER;
	}
	line=&core->lines[desc->offset];
	if(desc->owns_request)r=EALREADY;
	else if(line->transitioning)r=EPROBE_DEFER;
	else if(line->requested){
		if(!shared||!line->shared||line->flags!=desc->flags)r=EBUSY;
		else{
			line->request_count++;
			desc->owns_request=true;
		}
	}
	else{
		line->requested=true;
		line->shared=shared;
		line->transitioning=true;
		line->request_count=1;
		strlcpy(line->label,label?:"",GPIO_LINE_LABEL_SIZE);
		line->flags=desc->flags;
		desc->owns_request=true;
		first=true;
	}
	spinlock_unlock(&core->lock);
	if(r||!first)return r;
	if(desc->chip->ops->request)r=desc->chip->ops->request(desc->chip,desc->offset);
	if(r)goto rollback;
	if(desc->chip->ops->get_direction)
		direction=desc->chip->ops->get_direction(desc->chip,desc->offset);
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		line->direction=direction;
		line->transitioning=false;
	}
	spinlock_unlock(&core->lock);
	if(notify_event)
		gpio_line_changed(desc->chip,desc->offset,GPIO_NOTIFY_REQUESTED);
	return 0;
rollback:
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		line->requested=false;
		line->shared=false;
		line->transitioning=false;
		line->request_count=0;
		line->label[0]=0;
		line->flags=0;
		desc->owns_request=false;
	}
	spinlock_unlock(&core->lock);
	return r;
}

int gpiod_request_nonotify(gpio_desc*desc,const char*label){
	return gpiod_request_common(desc,label,false,false);
}

int gpiod_request(gpio_desc*desc,const char*label){
	return gpiod_request_common(desc,label,true,false);
}

int gpiod_request_shared(gpio_desc*desc,const char*label){
	return gpiod_request_common(desc,label,true,true);
}

static bool gpiod_free_common(gpio_desc*desc){
	struct gpio_core_data*core;
	struct gpio_line_state*line;
	bool released=false;
	if(!desc||!desc->chip||!(core=gpio_chip_core(desc->chip)))return false;
	spinlock_lock(&core->lock);
	if(desc->owns_request){
		line=&core->lines[desc->offset];
		desc->owns_request=false;
		if(line->request_count)line->request_count--;
		if(!line->request_count){
			line->transitioning=true;
			released=true;
		}
	}
	spinlock_unlock(&core->lock);
	if(released&&desc->chip->ops->free)
		desc->chip->ops->free(desc->chip,desc->offset);
	spinlock_lock(&core->lock);
	if(released){
		line->requested=false;
		line->shared=false;
		line->transitioning=false;
		line->label[0]=0;
		line->flags=0;
		line->cdev_flags=0;
		line->debounce_us=0;
		line->cdev_flags_valid=false;
	}
	spinlock_unlock(&core->lock);
	return released;

}

void gpiod_free_nonotify(gpio_desc*desc){
	(void)gpiod_free_common(desc);

}

void gpiod_free(gpio_desc*desc){
	if(gpiod_free_common(desc))
		gpio_line_changed(desc->chip,desc->offset,GPIO_NOTIFY_RELEASED);
}

int gpio_desc_validate(gpio_desc*desc){
	if(unlikely(!desc||!desc->chip||!desc->chip->registered||desc->offset>=desc->chip->ngpio))return EINVAL;
	return 0;
}

int gpiod_get_direction(gpio_desc*desc){
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	if(!desc->chip->ops->get_direction)return ENOTSUP;
	return desc->chip->ops->get_direction(desc->chip,desc->offset);
}

static int gpiod_direction_input_common(gpio_desc*desc,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	if((r=desc->chip->ops->direction_input(desc->chip,desc->offset))!=0)return r;
	requested=desc->owns_request;
	if((core=gpio_chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].direction=GPIO_DIRECTION_INPUT;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_line_changed(desc->chip,desc->offset,
		GPIO_NOTIFY_CONFIG);
	return 0;
}

int gpiod_direction_input_nonotify(gpio_desc*desc){
	return gpiod_direction_input_common(desc,false);
}

int gpiod_direction_input(gpio_desc*desc){
	return gpiod_direction_input_common(desc,true);
}

bool gpio_desc_logical_to_physical(gpio_desc*desc,bool value){
	return value^!!(desc->flags&GPIO_ACTIVE_LOW);
}

int gpio_desc_set_physical(gpio_desc*desc,bool value,bool direction){
	gpio_chip*chip=desc->chip;
	if(desc->flags&GPIO_SINGLE_ENDED){
		if((desc->flags&GPIO_OPEN_DRAIN)==GPIO_OPEN_DRAIN){
			if(value)return chip->ops->direction_input(chip,desc->offset);
			return chip->ops->direction_output(chip,desc->offset,false);
		}
		if(!value)return chip->ops->direction_input(chip,desc->offset);
		return chip->ops->direction_output(chip,desc->offset,true);
	}
	if(direction)return chip->ops->direction_output(chip,desc->offset,value);
	return chip->ops->set(chip,desc->offset,value);
}

static int gpiod_direction_output_common(gpio_desc*desc,bool value,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	if((r=gpio_desc_set_physical(desc,gpio_desc_logical_to_physical(desc,value),true))!=0)return r;
	requested=desc->owns_request;
	if((core=gpio_chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].direction=GPIO_DIRECTION_OUTPUT;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_line_changed(desc->chip,desc->offset,
		GPIO_NOTIFY_CONFIG);
	return 0;
}

int gpiod_direction_output_nonotify(gpio_desc*desc,bool value){
	return gpiod_direction_output_common(desc,value,false);
}

int gpiod_direction_output(gpio_desc*desc,bool value){
	return gpiod_direction_output_common(desc,value,true);
}
