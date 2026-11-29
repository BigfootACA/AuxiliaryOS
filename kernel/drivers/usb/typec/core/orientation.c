/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB Type-C orientation-switch registry and graph lookup. */

#define TAG "typec-orientation"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/typec.h>
#include"typec-core.h"

static spinlock typec_switch_lock=spinlock_initiator;
static typec_switch_dev*typec_switches;

static bool typec_switch_property(const of_node*node){
	fdt tree;
	if(!node||!(tree=of_node_get_fdt((of_node*)node)))return false;
	return fdt_getprop(tree,node->node,"orientation-switch",NULL)!=NULL;
}

static typec_switch_dev*typec_switch_find_locked(fdt tree,int node){
	for(typec_switch_dev*sw=typec_switches;sw;sw=sw->next)
		if(sw->tree==tree&&sw->node==node&&sw->registered&&!sw->unregistering)return sw;
	return NULL;
}

static bool typec_switch_has(const typec_switch*handle,const typec_switch_dev*sw){
	for(unsigned i=0;i<handle->count;i++)if(handle->devices[i]==sw)return true;
	return false;
}

typec_switch_dev*typec_switch_register(device*provider,const typec_switch_desc*desc){
	typec_switch_dev*sw;
	typec_switch_dev*it;
	const of_node*node;
	fdt tree;
	if(unlikely(!provider||!desc||!desc->set))return PSETERR(EINVAL);
	node=desc->of_node?desc->of_node:&provider->of;
	if(unlikely(!(tree=of_node_get_fdt((of_node*)node))))return PSETERR(ENODEV);
	if(unlikely(!(sw=zalloc(sizeof(*sw)))))return PSETERR(ENOMEM);
	sw->provider=provider;
	sw->tree=tree;
	sw->node=node->node;
	sw->name=desc->name&&desc->name[0]?desc->name:provider->id;
	sw->set=desc->set;
	sw->set_port=desc->set_port;
	sw->driver_data=desc->driver_data;
	sw->users=1;
	mutex_init(&sw->lock,sw->name);
	spinlock_lock(&typec_switch_lock);
	for(it=typec_switches;it;it=it->next)
		if(it->tree==tree&&it->node==sw->node&&it->registered)break;
	if(it){
		spinlock_unlock(&typec_switch_lock);
		free(sw);
		return PSETERR(EEXIST);
	}
	sw->registered=true;
	sw->next=typec_switches;
	typec_switches=sw;
	spinlock_unlock(&typec_switch_lock);
	errno=0;
	return sw;
}

void typec_switch_unregister(typec_switch_dev*sw){
	typec_switch_dev**at;
	bool release=false;
	if(!sw)return;
	spinlock_lock(&typec_switch_lock);
	for(at=&typec_switches;*at&&*at!=sw;at=&(*at)->next);
	if(!*at||!sw->registered||sw->unregistering){
		spinlock_unlock(&typec_switch_lock);
		return;
	}
	sw->unregistering=true;
	*at=sw->next;
	sw->next=NULL;
	spinlock_unlock(&typec_switch_lock);
	(void)mutex_lock_uninterruptible(&sw->lock);
	sw->registered=false;
	mutex_unlock(&sw->lock);
	spinlock_lock(&typec_switch_lock);
	if(sw->users)sw->users--;
	if(!sw->users)release=true;
	spinlock_unlock(&typec_switch_lock);
	if(release)free(sw);
}

typec_switch*typec_switch_get_node(const of_node*consumer){
	typec_switch*handle;
	of_node endpoint;
	of_node previous;
	of_node remote;
	fdt tree;
	bool have_previous=false;
	bool connection=false;
	int r;
	if(unlikely(!consumer||!(tree=of_node_get_fdt((of_node*)consumer))))return PSETERR(EINVAL);
	if(unlikely(!(handle=zalloc(sizeof(*handle)))))return PSETERR(ENOMEM);
	while(of_graph_get_next_endpoint((of_node*)consumer,have_previous?&previous:NULL,&endpoint)==0){
		previous=endpoint;
		have_previous=true;
		if(of_graph_get_remote_port_parent(&endpoint,&remote)!=0||!typec_switch_property(&remote))continue;
		connection=true;
		spinlock_lock(&typec_switch_lock);
		typec_switch_dev*sw=typec_switch_find_locked(tree,remote.node);
		if(sw&&typec_switch_has(handle,sw)){
			spinlock_unlock(&typec_switch_lock);
			continue;
		}
		if(!sw)r=EPROBE_DEFER;
		else if(sw->users==UINT_MAX)r=EOVERFLOW;
		else if(handle->count>=ARRAY_SIZE(handle->devices))r=E2BIG;
		else{
			sw->users++;
			handle->devices[handle->count++]=sw;
			r=0;
		}
		spinlock_unlock(&typec_switch_lock);
		if(r){
			typec_switch_put(handle);
			return PSETERR(r);
		}
	}
	if(!connection){
		free(handle);
		errno=0;
		return NULL;
	}
	if(!handle->count){
		free(handle);
		return PSETERR(EPROBE_DEFER);
	}
	errno=0;
	return handle;
}

typec_switch*typec_switch_get(device*consumer){
	if(consumer)return typec_switch_get_node(&consumer->of);
	return PSETERR(EINVAL);
}

typec_switch*typec_switch_get_provider(const of_node*provider){
	fdt tree=provider?of_node_get_fdt((of_node*)provider):NULL;
	typec_switch*handle;
	typec_switch_dev*sw;
	int r=0;
	if(!tree)return PSETERR(EINVAL);
	if(!(handle=zalloc(sizeof(*handle))))return PSETERR(ENOMEM);
	spinlock_lock(&typec_switch_lock);
	sw=typec_switch_find_locked(tree,provider->node);
	if(!sw)r=ENODEV;
	else if(sw->users==UINT_MAX)r=EOVERFLOW;
	else{
		sw->users++;
		handle->devices[handle->count++]=sw;
	}
	spinlock_unlock(&typec_switch_lock);
	if(r){
		free(handle);
		return PSETERR(r);
	}
	errno=0;
	return handle;
}

void typec_switch_put(typec_switch*handle){
	if(!handle)return;
	for(unsigned i=0;i<handle->count;i++){
		typec_switch_dev*sw=handle->devices[i];
		bool release=false;
		spinlock_lock(&typec_switch_lock);
		if(sw->users)sw->users--;
		if(!sw->users&&!sw->registered)release=true;
		spinlock_unlock(&typec_switch_lock);
		if(release)free(sw);
	}
	free(handle);
}

static int typec_switch_apply(typec_switch*handle,typec_orientation orientation,bool report_port,bool connected){
	if(unlikely(orientation<TYPEC_ORIENTATION_NONE||orientation>TYPEC_ORIENTATION_REVERSE))return EINVAL;
	if(!handle)return 0;
	for(unsigned i=0;i<handle->count;i++){
		typec_switch_dev*sw=handle->devices[i];
		int r=mutex_lock(&sw->lock);
		if(r)return r;
		if(!sw->registered||sw->unregistering)r=ENODEV;
		else if(report_port&&sw->set_port)r=sw->set_port(sw,connected,orientation);
		else if(report_port&&connected&&orientation==TYPEC_ORIENTATION_NONE)r=0;
		else r=sw->set(sw,orientation);
		mutex_unlock(&sw->lock);
		if(r&&r!=ENOTSUP)return r;
	}
	return 0;
}

int typec_switch_set(typec_switch*handle,typec_orientation orientation){
	return typec_switch_apply(handle,orientation,false,false);
}

int typec_switch_set_port(typec_switch*handle,bool connected,typec_orientation orientation){
	return typec_switch_apply(handle,connected?orientation:TYPEC_ORIENTATION_NONE,true,connected);
}

void typec_switch_set_drvdata(typec_switch_dev*sw,void*data){
	if(sw)sw->driver_data=data;
}

void*typec_switch_get_drvdata(typec_switch_dev*sw){
	return sw?sw->driver_data:NULL;
}

const char*typec_orientation_string(typec_orientation orientation){
	switch(orientation){
		case TYPEC_ORIENTATION_NONE:return "none";
		case TYPEC_ORIENTATION_NORMAL:return "normal";
		case TYPEC_ORIENTATION_REVERSE:return "reverse";
		default:return "unknown";
	}
}
