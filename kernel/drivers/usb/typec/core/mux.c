/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB Type-C mode-mux registry and graph lookup. */

#define TAG "typec-mux"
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

static spinlock typec_mux_lock=spinlock_initiator;
static typec_mux_dev*typec_muxes;

static bool typec_mux_property(const of_node*node){
	fdt tree;
	if(!node||!(tree=of_node_get_fdt((of_node*)node)))return false;
	return fdt_getprop(tree,node->node,"mode-switch",NULL)!=NULL;
}

static typec_mux_dev*typec_mux_find_locked(fdt tree,int node){
	for(typec_mux_dev*mux=typec_muxes;mux;mux=mux->next)
		if(mux->tree==tree&&mux->node==node&&mux->registered&&!mux->unregistering)return mux;
	return NULL;
}

static bool typec_mux_has(const typec_mux*handle,const typec_mux_dev*mux){
	for(unsigned i=0;i<handle->count;i++)if(handle->devices[i]==mux)return true;
	return false;
}

typec_mux_dev*typec_mux_register(device*provider,const typec_mux_desc*desc){
	typec_mux_dev*mux;
	typec_mux_dev*it;
	const of_node*node;
	fdt tree;
	if(unlikely(!provider||!desc||!desc->set))return PSETERR(EINVAL);
	node=desc->of_node?desc->of_node:&provider->of;
	if(unlikely(!(tree=of_node_get_fdt((of_node*)node))))return PSETERR(ENODEV);
	if(unlikely(!(mux=zalloc(sizeof(*mux)))))return PSETERR(ENOMEM);
	mux->provider=provider;
	mux->tree=tree;
	mux->node=node->node;
	mux->name=desc->name&&desc->name[0]?desc->name:provider->id;
	mux->set=desc->set;
	mux->driver_data=desc->driver_data;
	mux->users=1;
	mutex_init(&mux->lock,mux->name);
	spinlock_lock(&typec_mux_lock);
	for(it=typec_muxes;it;it=it->next)
		if(it->tree==tree&&it->node==mux->node&&it->registered)break;
	if(it){
		spinlock_unlock(&typec_mux_lock);
		free(mux);
		return PSETERR(EEXIST);
	}
	mux->registered=true;
	mux->next=typec_muxes;
	typec_muxes=mux;
	spinlock_unlock(&typec_mux_lock);
	errno=0;
	return mux;
}

void typec_mux_unregister(typec_mux_dev*mux){
	typec_mux_dev**at;
	bool release=false;
	if(!mux)return;
	spinlock_lock(&typec_mux_lock);
	for(at=&typec_muxes;*at&&*at!=mux;at=&(*at)->next);
	if(!*at||!mux->registered||mux->unregistering){
		spinlock_unlock(&typec_mux_lock);
		return;
	}
	mux->unregistering=true;
	*at=mux->next;
	mux->next=NULL;
	spinlock_unlock(&typec_mux_lock);
	(void)mutex_lock_uninterruptible(&mux->lock);
	mux->registered=false;
	mutex_unlock(&mux->lock);
	spinlock_lock(&typec_mux_lock);
	if(mux->users)mux->users--;
	if(!mux->users)release=true;
	spinlock_unlock(&typec_mux_lock);
	if(release)free(mux);
}

typec_mux*typec_mux_get_node(const of_node*consumer){
	typec_mux*handle;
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
		if(of_graph_get_remote_port_parent(&endpoint,&remote)!=0||!typec_mux_property(&remote))continue;
		connection=true;
		spinlock_lock(&typec_mux_lock);
		typec_mux_dev*mux=typec_mux_find_locked(tree,remote.node);
		if(mux&&typec_mux_has(handle,mux)){
			spinlock_unlock(&typec_mux_lock);
			continue;
		}
		if(!mux)r=EPROBE_DEFER;
		else if(mux->users==UINT_MAX)r=EOVERFLOW;
		else if(handle->count>=ARRAY_SIZE(handle->devices))r=E2BIG;
		else{
			mux->users++;
			handle->devices[handle->count++]=mux;
			r=0;
		}
		spinlock_unlock(&typec_mux_lock);
		if(r){
			typec_mux_put(handle);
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

typec_mux*typec_mux_get(device*consumer){
	if(consumer)return typec_mux_get_node(&consumer->of);
	return PSETERR(EINVAL);
}

void typec_mux_put(typec_mux*handle){
	if(!handle)return;
	for(unsigned i=0;i<handle->count;i++){
		typec_mux_dev*mux=handle->devices[i];
		bool release=false;
		spinlock_lock(&typec_mux_lock);
		if(mux->users)mux->users--;
		if(!mux->users&&!mux->registered)release=true;
		spinlock_unlock(&typec_mux_lock);
		if(release)free(mux);
	}
	free(handle);
}

int typec_mux_set(typec_mux*handle,const typec_mux_state*state){
	if(unlikely(!state))return EINVAL;
	if(!handle)return 0;
	for(unsigned i=0;i<handle->count;i++){
		typec_mux_dev*mux=handle->devices[i];
		int r=mutex_lock(&mux->lock);
		if(r)return r;
		if(!mux->registered||mux->unregistering)r=ENODEV;
		else r=mux->set(mux,state);
		mutex_unlock(&mux->lock);
		if(r&&r!=ENOTSUP)return r;
	}
	return 0;
}

void typec_mux_set_drvdata(typec_mux_dev*mux,void*data){
	if(mux)mux->driver_data=data;
}

void*typec_mux_get_drvdata(typec_mux_dev*mux){
	return mux?mux->driver_data:NULL;
}
