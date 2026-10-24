/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic backlight provider registry and device-tree consumer API. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/backlight.h>

static spinlock backlight_devices_lock=spinlock_initiator;
static backlight_device*backlight_devices;

static bool backlight_node_equal(const of_node*a,const of_node*b){
	return a&&b&&a->fdt==b->fdt&&a->node==b->node;
}

int backlight_device_register(backlight_device*backlight){
	backlight_device*iter;
	bool invalid=!backlight||!backlight->name||!*backlight->name||!backlight->dev||!backlight->ops;
	if(!invalid)invalid=!backlight->ops->set_brightness||!backlight->max_brightness||backlight->brightness>backlight->max_brightness;
	if(unlikely(invalid))return EINVAL;
	mutex_init(&backlight->lock,backlight->name);
	spinlock_lock(&backlight_devices_lock);
	for(iter=backlight_devices;iter;iter=iter->next)
		if(iter==backlight||iter->dev==backlight->dev||!strcmp(iter->name,backlight->name))break;
	if(iter||backlight->registered){
		spinlock_unlock(&backlight_devices_lock);
		return EEXIST;
	}
	backlight->next=backlight_devices;
	backlight_devices=backlight;
	backlight->registered=true;
	backlight->enabled=false;
	backlight->unregistering=false;
	spinlock_unlock(&backlight_devices_lock);
	return 0;
}

int backlight_device_unregister(backlight_device*backlight){
	backlight_device**at;
	int r;
	if(unlikely(!backlight))return EINVAL;
	spinlock_lock(&backlight_devices_lock);
	for(at=&backlight_devices;*at&&*at!=backlight;at=&(*at)->next);
	if(!*at||!backlight->registered){
		spinlock_unlock(&backlight_devices_lock);
		return ENOENT;
	}
	if(backlight->users){
		spinlock_unlock(&backlight_devices_lock);
		return EBUSY;
	}
	backlight->unregistering=true;
	spinlock_unlock(&backlight_devices_lock);
	if((r=backlight_disable(backlight))!=0&&r!=ENODEV){
		spinlock_lock(&backlight_devices_lock);
		backlight->unregistering=false;
		spinlock_unlock(&backlight_devices_lock);
		return r;
	}
	spinlock_lock(&backlight_devices_lock);
	for(at=&backlight_devices;*at&&*at!=backlight;at=&(*at)->next);
	if(*at)*at=backlight->next;
	backlight->next=NULL;
	backlight->registered=false;
	backlight->unregistering=false;
	spinlock_unlock(&backlight_devices_lock);
	return 0;
}

backlight_device*backlight_find_by_node(const of_node*node){
	backlight_device*iter;
	if(unlikely(!node))return NULL;
	spinlock_lock(&backlight_devices_lock);
	for(iter=backlight_devices;iter;iter=iter->next)
		if(iter->registered&&!iter->unregistering&&iter->dev&&backlight_node_equal(&iter->dev->of,node))break;
	spinlock_unlock(&backlight_devices_lock);
	return iter;
}

backlight_device*backlight_get_by_node(const of_node*node){
	backlight_device*backlight=NULL;
	if(unlikely(!node))EPRET(EINVAL);
	spinlock_lock(&backlight_devices_lock);
	for(backlight=backlight_devices;backlight;backlight=backlight->next)
		if(backlight->registered&&!backlight->unregistering&&backlight->dev&&backlight_node_equal(&backlight->dev->of,node))break;
	if(backlight){
		if(backlight->users==UINT_MAX){
			spinlock_unlock(&backlight_devices_lock);
			EPRET(EOVERFLOW);
		}
		backlight->users++;
	}
	spinlock_unlock(&backlight_devices_lock);
	if(!backlight)EPRET(EPROBE_DEFER);
	errno=0;
	return backlight;
}

backlight_device*backlight_get_by_phandle(device*consumer,const char*property){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!property||!*property))EPRET(EINVAL);
	r=of_parse_phandle_with_fixed_args(&consumer->of,property,0,0,&args);
	if(r)EPRET(r);
	return backlight_get_by_node(&args.node);
}

int backlight_put(backlight_device*backlight){
	if(unlikely(!backlight))return EINVAL;
	spinlock_lock(&backlight_devices_lock);
	if(!backlight->registered||!backlight->users){
		spinlock_unlock(&backlight_devices_lock);
		return ENOENT;
	}
	backlight->users--;
	spinlock_unlock(&backlight_devices_lock);
	return 0;
}

int backlight_set_brightness(backlight_device*backlight,unsigned brightness){
	int r;
	if(unlikely(!backlight||brightness>backlight->max_brightness))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled){
		r=backlight->ops->set_brightness(backlight,brightness);
		if(!r)backlight->brightness=brightness;
	}else{
		backlight->brightness=brightness;
		r=0;
	}
	mutex_unlock(&backlight->lock);
	return r;
}

int backlight_get_brightness(backlight_device*backlight,unsigned*brightness){
	unsigned value;
	int r;
	if(unlikely(!backlight||!brightness))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled&&backlight->ops->get_brightness){
		r=backlight->ops->get_brightness(backlight,&value);
		if(!r)*brightness=MIN(value,backlight->max_brightness);
	}else{
		*brightness=backlight->brightness;
		r=0;
	}
	mutex_unlock(&backlight->lock);
	return r;
}

int backlight_enable(backlight_device*backlight){
	int r;
	if(unlikely(!backlight))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	if(!backlight->registered||backlight->unregistering)r=ENODEV;
	else if(backlight->enabled)r=0;
	else{
		r=backlight->ops->set_brightness(
			backlight,backlight->brightness
		);
		if(!r)backlight->enabled=true;
	}
	mutex_unlock(&backlight->lock);
	return r;
}

int backlight_disable(backlight_device*backlight){
	int r;
	if(unlikely(!backlight))return EINVAL;
	if((r=mutex_lock(&backlight->lock))!=0)return r;
	if(!backlight->registered)r=ENODEV;
	else if(!backlight->enabled)r=0;
	else if((r=backlight->ops->set_brightness(backlight,0))==0)
		backlight->enabled=false;
	mutex_unlock(&backlight->lock);
	return r;
}
