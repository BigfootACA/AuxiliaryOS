/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<assert.h>
#include<defines.h>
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
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include"../gpio-internal.h"

int gpiod_get_value(gpio_desc*desc){
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	r=desc->chip->ops->get(desc->chip,desc->offset);
	if(r<0)return EIO;
	if(r>1)return r;
	return (!!r)^!!(desc->flags&GPIO_ACTIVE_LOW);
}

unsigned gpio_flags_to_internal(uint64_t flags){
	unsigned out=0;
	if(flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW)out|=GPIO_ACTIVE_LOW;
	if(flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)out|=GPIO_OPEN_DRAIN;
	else if(flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE)out|=GPIO_OPEN_SOURCE;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_UP)out|=GPIO_PULL_UP;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN)out|=GPIO_PULL_DOWN;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_DISABLED)out|=GPIO_BIAS_DISABLED;
	return out;
}

uint64_t gpio_flags_from_internal(unsigned flags){
	uint64_t out=0;
	if(flags&GPIO_ACTIVE_LOW)out|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	if((flags&GPIO_OPEN_DRAIN)==GPIO_OPEN_DRAIN)
		out|=GPIO_V2_LINE_FLAG_OPEN_DRAIN;
	else if(flags&GPIO_OPEN_SOURCE)out|=GPIO_V2_LINE_FLAG_OPEN_SOURCE;
	if(flags&GPIO_PULL_UP)out|=GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
	if(flags&GPIO_PULL_DOWN)out|=GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
	if(flags&GPIO_BIAS_DISABLED)out|=GPIO_V2_LINE_FLAG_BIAS_DISABLED;
	return out;
}

int gpiod_set_value(gpio_desc*desc,bool value){
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	return gpio_desc_set_physical(desc,gpio_desc_logical_to_physical(desc,value),false);
}

static int gpiod_set_config_common(gpio_desc*desc,unsigned flags,bool notify){
	struct gpio_core_data*core;
	bool requested;
	int r;
	if((r=gpio_desc_validate(desc)))return r;
	if(flags&(GPIO_PULL_UP|GPIO_PULL_DOWN|GPIO_BIAS_DISABLED)){
		if(!desc->chip->ops->set_config)return ENOTSUP;
		if((r=desc->chip->ops->set_config(desc->chip,desc->offset,flags)))return r;
	}
	desc->flags=flags;
	requested=desc->owns_request;
	if(requested&&(core=gpio_chip_core(desc->chip))){
		spinlock_lock(&core->lock);
		core->lines[desc->offset].flags=flags;
		spinlock_unlock(&core->lock);
	}
	if(requested&&notify)gpio_line_changed(desc->chip,desc->offset,
		GPIO_NOTIFY_CONFIG);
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
	if(unlikely(!chip||!out||offset>=chip->ngpio||!(core=gpio_chip_core(chip))))return EINVAL;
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

int gpio_line_set_cdev_config(
	gpio_chip*chip,unsigned offset,uint64_t flags,uint32_t debounce_us
){
	struct gpio_core_data*core;
	if(unlikely(!chip||offset>=chip->ngpio||!(core=gpio_chip_core(chip))))return EINVAL;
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

unsigned gpiod_get_offset(gpio_desc*desc){
	return desc?desc->offset:UINT_MAX;
}

unsigned gpiod_get_flags(gpio_desc*desc){
	return desc?desc->flags:0;
}

gpio_chip*gpiod_get_chip(gpio_desc*desc){
	return desc?desc->chip:NULL;
}

int gpiod_to_irq(gpio_desc*desc,unsigned*out){
	gpio_chip*chip;
	irq_domain*domain;
	fdt tree;
	unsigned irq;
	int node,r=0;
	if(unlikely(!out||(r=gpio_desc_validate(desc))!=0))return out?r:EINVAL;
	chip=desc->chip;
	if(chip->of_node_valid){
		tree=chip->of_fdt;
		node=chip->of_node;
	}
	else{
		if(!chip->dev)return ENODEV;
		tree=of_node_get_fdt(&chip->dev->of);
		node=chip->dev->of.node;
	}
	if(!tree||node<0)return ENODEV;
	if(!(domain=irq_domain_find(tree,node)))return EPROBE_DEFER;
	irq=irq_find_mapping(domain,desc->offset);
	if(irq==IRQ_SPURIOUS)r=irq_domain_create_mapping(domain,desc->offset,IRQ_TYPE_NONE,&irq);
	if(r)return r;
	if(irq==IRQ_SPURIOUS)return ENXIO;
	*out=irq;
	return 0;
}

static int apply_hog(gpio_chip*chip,fdt tree,int node){
	const fdt32_t*gpios;
	gpio_desc*desc;
	const char*name;
	uint32_t args[OF_MAX_PHANDLE_ARGS];
	int cells,len,r;
	unsigned offset,flags=0;
	gpios=fdt_getprop(tree,node,"gpios",&len);
	if(!gpios||len<(int)sizeof(*gpios))return EINVAL;
	if(chip->ops->of_xlate){
		cells=len%(int)sizeof(*gpios)?-1:len/(int)sizeof(*gpios);
		if(cells<=0||cells>OF_MAX_PHANDLE_ARGS)return EINVAL;
		for(int i=0;i<cells;i++)args[i]=fdt32_to_cpu(gpios[i]);
		r=chip->ops->of_xlate(chip,args,(unsigned)cells,&offset,&flags);
		if(r)return r;
	}else{
		offset=fdt32_to_cpu(gpios[0]);
		if(len>=(int)(2*sizeof(*gpios)))flags=fdt32_to_cpu(gpios[1]);
	}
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
done:
	gpiod_put(desc);
	return r;
}

int gpiochip_apply_hogs(gpio_chip*chip){
	fdt tree;
	int node,parent,r;
	if(unlikely(!chip||!chip->dev))return EINVAL;
	tree=chip->of_node_valid?chip->of_fdt:of_node_get_fdt(&chip->dev->of);
	parent=chip->of_node_valid?chip->of_node:chip->dev->of.node;
	if(!tree)return 0;
	if((node=fdt_first_subnode(tree,parent))<0)return 0;
	do{
		if(!fdt_getprop(tree,node,"gpio-hog",NULL))continue;
		if((r=apply_hog(chip,tree,node)))return r;
	}while((node=fdt_next_subnode(tree,node))>=0);
	return 0;
}
