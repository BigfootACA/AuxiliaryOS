/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Shared provider and consumer framework for hardware utilization counters. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/devfreq_event.h>

static spinlock devfreq_event_lock=spinlock_initiator;
static devfreq_event_device*devfreq_events;

int devfreq_event_register(
	devfreq_event_device*event,device*dev,const devfreq_event_desc*desc
){
	devfreq_event_device*it;
	if(unlikely(!event||!dev||!desc||!desc->name||!desc->name[0]||!desc->ops||!desc->ops->set_event||!desc->ops->get_event))RET(EINVAL);
	spinlock_lock(&devfreq_event_lock);
	for(it=devfreq_events;it;it=it->next)
		if(it==event||(it->dev==dev&&!strcmp(it->desc->name,desc->name)))break;
	if(it){
		spinlock_unlock(&devfreq_event_lock);
		RET(EEXIST);
	}
	mutex_init(&event->lock,desc->name);
	event->dev=dev,event->desc=desc;
	event->enable_count=0,event->users=0,event->unregistering=false;
	event->next=devfreq_events,devfreq_events=event,event->registered=true;
	spinlock_unlock(&devfreq_event_lock);
	return 0;
}

int devfreq_event_unregister(devfreq_event_device*event){
	devfreq_event_device**at;
	int r;
	if(unlikely(!event))RET(EINVAL);
	if(unlikely((r=mutex_lock_uninterruptible(&event->lock))!=0))return r;
	spinlock_lock(&devfreq_event_lock);
	for(at=&devfreq_events;*at&&*at!=event;at=&(*at)->next);
	if(!*at||!event->registered)r=ENOENT;
	else if(event->users||event->enable_count)r=EBUSY;
	else{
		event->unregistering=true;
		*at=event->next;
		event->next=NULL,event->registered=false;
		r=0;
	}
	spinlock_unlock(&devfreq_event_lock);
	mutex_unlock(&event->lock);
	return r;
}

devfreq_event_device*devfreq_event_get_by_phandle(
	device*consumer,const char*property,unsigned index
){
	devfreq_event_device*event;
	device*provider;
	of_node node;
	fdt tree;
	uint32_t phandle;
	int r;
	if(unlikely(!consumer||!property||!property[0]||index>INT_MAX))EPRET(EINVAL);
	r=of_read_u32_index(&consumer->of,property,(int)index,&phandle);
	if(r<0)EPRET(r== -FDT_ERR_NOTFOUND?ENOENT:EINVAL);
	if(r)EPRET(r);
	if((r=of_find_node_by_phandle(&consumer->of,phandle,&node))!=0)EPRET(r);
	tree=of_node_get_fdt(&node);
	provider=device_find_by_node(tree,node.node);
	spinlock_lock(&devfreq_event_lock);
	for(event=devfreq_events;event;event=event->next)
		if(event->registered&&!event->unregistering&&event->dev==provider&&provider&&provider->status==DEVICE_STARTED)break;
	if(event){
		if(event->users==UINT_MAX)r=EOVERFLOW,event=NULL;
		else event->users++,r=0;
	}else r=EPROBE_DEFER;
	spinlock_unlock(&devfreq_event_lock);
	if(!event)EPRET(r);
	return event;
}

int devfreq_event_get_count(device*consumer,const char*property){
	if(unlikely(!consumer||!property||!property[0]))RET(EINVAL);
	return of_count_u32(&consumer->of,property);
}

void devfreq_event_put(devfreq_event_device*event){
	if(!event)return;
	spinlock_lock(&devfreq_event_lock);
	if(WARN_ON(!event->users)){
		spinlock_unlock(&devfreq_event_lock);
		return;
	}
	event->users--;
	spinlock_unlock(&devfreq_event_lock);
}

int devfreq_event_enable(devfreq_event_device*event){
	int r;
	if(unlikely(!event||!event->desc||!event->desc->ops))RET(EINVAL);
	if(unlikely((r=mutex_lock(&event->lock))!=0))return r;
	if(!event->registered||event->unregistering)r=ENODEV;
	else if(event->enable_count==UINT_MAX)r=EOVERFLOW;
	else{
		if(event->enable_count||!event->desc->ops->enable)r=0;
		else r=event->desc->ops->enable(event);
		if(!r)event->enable_count++;
	}
	mutex_unlock(&event->lock);
	return r;
}

int devfreq_event_disable(devfreq_event_device*event){
	int r;
	if(unlikely(!event||!event->desc||!event->desc->ops))RET(EINVAL);
	if(unlikely((r=mutex_lock(&event->lock))!=0))return r;
	if(!event->registered||event->unregistering)r=ENODEV;
	else if(!event->enable_count)r=EINVAL;
	else{
		if(event->enable_count>1||!event->desc->ops->disable)r=0;
		else r=event->desc->ops->disable(event);
		if(!r)event->enable_count--;
	}
	mutex_unlock(&event->lock);
	return r;
}

bool devfreq_event_is_enabled(devfreq_event_device*event){
	bool enabled=false;
	if(!event)return false;
	if(mutex_lock_uninterruptible(&event->lock)!=0)return false;
	enabled=event->registered&&!event->unregistering&&event->enable_count;
	mutex_unlock(&event->lock);
	return enabled;
}

int devfreq_event_set(devfreq_event_device*event){
	int r;
	if(unlikely(!event||!event->desc||!event->desc->ops||!event->desc->ops->set_event))RET(EINVAL);
	if(unlikely((r=mutex_lock(&event->lock))!=0))return r;
	if(!event->registered||event->unregistering)r=ENODEV;
	else if(!event->enable_count)r=EPERM;
	else r=event->desc->ops->set_event(event);
	mutex_unlock(&event->lock);
	return r;
}

int devfreq_event_get(devfreq_event_device*event,devfreq_event_data*data){
	int r;
	if(unlikely(!event||!data||!event->desc||!event->desc->ops||!event->desc->ops->get_event))RET(EINVAL);
	data->load_count=0,data->total_count=0;
	if(unlikely((r=mutex_lock(&event->lock))!=0))return r;
	if(!event->registered||event->unregistering)r=ENODEV;
	else if(!event->enable_count)r=EPERM;
	else r=event->desc->ops->get_event(event,data);
	mutex_unlock(&event->lock);
	if(r)data->load_count=0,data->total_count=0;
	return r;
}

int devfreq_event_reset(devfreq_event_device*event){
	int r;
	if(unlikely(!event||!event->desc||!event->desc->ops))RET(EINVAL);
	if(unlikely((r=mutex_lock(&event->lock))!=0))return r;
	if(!event->registered||event->unregistering)r=ENODEV;
	else if(!event->enable_count)r=EPERM;
	else if(event->desc->ops->reset)r=event->desc->ops->reset(event);
	else r=0;
	mutex_unlock(&event->lock);
	return r;
}
