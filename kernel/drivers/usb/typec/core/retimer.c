/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB Type-C retimer registry and graph lookup. */

#define TAG "typec-retimer"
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

static spinlock typec_retimer_lock=spinlock_initiator;
static typec_retimer_dev*typec_retimers;

static bool typec_retimer_property(const of_node*node){
	fdt tree;
	if(!node||!(tree=of_node_get_fdt((of_node*)node)))return false;
	return fdt_getprop(tree,node->node,"retimer-switch",NULL)!=NULL;
}

static typec_retimer_dev*typec_retimer_find_locked(fdt tree,int node){
	for(typec_retimer_dev*retimer=typec_retimers;retimer;retimer=retimer->next)
		if(retimer->tree==tree&&retimer->node==node&&retimer->registered&&!retimer->unregistering)return retimer;
	return NULL;
}

static bool typec_retimer_has(const typec_retimer*handle,const typec_retimer_dev*retimer){
	for(unsigned i=0;i<handle->count;i++)if(handle->devices[i]==retimer)return true;
	return false;
}

typec_retimer_dev*typec_retimer_register(device*provider,const typec_retimer_desc*desc){
	typec_retimer_dev*retimer;
	typec_retimer_dev*it;
	const of_node*node;
	fdt tree;
	if(unlikely(!provider||!desc||!desc->set))return PSETERR(EINVAL);
	node=desc->of_node?desc->of_node:&provider->of;
	if(unlikely(!(tree=of_node_get_fdt((of_node*)node))))return PSETERR(ENODEV);
	if(unlikely(!(retimer=zalloc(sizeof(*retimer)))))return PSETERR(ENOMEM);
	retimer->provider=provider;
	retimer->tree=tree;
	retimer->node=node->node;
	retimer->name=desc->name&&desc->name[0]?desc->name:provider->id;
	retimer->set=desc->set;
	retimer->driver_data=desc->driver_data;
	retimer->users=1;
	mutex_init(&retimer->lock,retimer->name);
	spinlock_lock(&typec_retimer_lock);
	for(it=typec_retimers;it;it=it->next)
		if(it->tree==tree&&it->node==retimer->node&&it->registered)break;
	if(it){
		spinlock_unlock(&typec_retimer_lock);
		free(retimer);
		return PSETERR(EEXIST);
	}
	retimer->registered=true;
	retimer->next=typec_retimers;
	typec_retimers=retimer;
	spinlock_unlock(&typec_retimer_lock);
	errno=0;
	return retimer;
}

void typec_retimer_unregister(typec_retimer_dev*retimer){
	typec_retimer_dev**at;
	bool release=false;
	if(!retimer)return;
	spinlock_lock(&typec_retimer_lock);
	for(at=&typec_retimers;*at&&*at!=retimer;at=&(*at)->next);
	if(!*at||!retimer->registered||retimer->unregistering){
		spinlock_unlock(&typec_retimer_lock);
		return;
	}
	retimer->unregistering=true;
	*at=retimer->next;
	retimer->next=NULL;
	spinlock_unlock(&typec_retimer_lock);
	(void)mutex_lock_uninterruptible(&retimer->lock);
	retimer->registered=false;
	mutex_unlock(&retimer->lock);
	spinlock_lock(&typec_retimer_lock);
	if(retimer->users)retimer->users--;
	if(!retimer->users)release=true;
	spinlock_unlock(&typec_retimer_lock);
	if(release)free(retimer);
}

typec_retimer*typec_retimer_get_node(const of_node*consumer){
	typec_retimer*handle;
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
		if(of_graph_get_remote_port_parent(&endpoint,&remote)!=0||!typec_retimer_property(&remote))continue;
		connection=true;
		spinlock_lock(&typec_retimer_lock);
		typec_retimer_dev*retimer=typec_retimer_find_locked(tree,remote.node);
		if(retimer&&typec_retimer_has(handle,retimer)){
			spinlock_unlock(&typec_retimer_lock);
			continue;
		}
		if(!retimer)r=EPROBE_DEFER;
		else if(retimer->users==UINT_MAX)r=EOVERFLOW;
		else if(handle->count>=ARRAY_SIZE(handle->devices))r=E2BIG;
		else{
			retimer->users++;
			handle->devices[handle->count++]=retimer;
			r=0;
		}
		spinlock_unlock(&typec_retimer_lock);
		if(r){
			typec_retimer_put(handle);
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

typec_retimer*typec_retimer_get(device*consumer){
	if(consumer)return typec_retimer_get_node(&consumer->of);
	return PSETERR(EINVAL);
}

void typec_retimer_put(typec_retimer*handle){
	if(!handle)return;
	for(unsigned i=0;i<handle->count;i++){
		typec_retimer_dev*retimer=handle->devices[i];
		bool release=false;
		spinlock_lock(&typec_retimer_lock);
		if(retimer->users)retimer->users--;
		if(!retimer->users&&!retimer->registered)release=true;
		spinlock_unlock(&typec_retimer_lock);
		if(release)free(retimer);
	}
	free(handle);
}

int typec_retimer_set(typec_retimer*handle,const typec_retimer_state*state){
	if(unlikely(!state))return EINVAL;
	if(!handle)return 0;
	for(unsigned i=0;i<handle->count;i++){
		typec_retimer_dev*retimer=handle->devices[i];
		int r=mutex_lock(&retimer->lock);
		if(r)return r;
		if(!retimer->registered||retimer->unregistering)r=ENODEV;
		else r=retimer->set(retimer,state);
		mutex_unlock(&retimer->lock);
		if(r&&r!=ENOTSUP)return r;
	}
	return 0;
}

void typec_retimer_set_drvdata(typec_retimer_dev*retimer,void*data){
	if(retimer)retimer->driver_data=data;
}

void*typec_retimer_get_drvdata(typec_retimer_dev*retimer){
	return retimer?retimer->driver_data:NULL;
}
