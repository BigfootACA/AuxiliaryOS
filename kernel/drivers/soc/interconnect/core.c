/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "interconnect"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/soc/interconnect.h>

struct icc_path{
	device*consumer;
	icc_endpoint source;
	icc_endpoint destination;
	uint32_t average;
	uint32_t peak;
	mutex lock;
	bool active;
	/* An endpoint whose provider no driver binds: no vote is ever made. */
	bool unmanaged;
};

static spinlock icc_lock=spinlock_initiator;
static icc_provider*icc_providers;

static icc_provider*icc_find_provider(fdt tree,int node){
	icc_provider*provider;
	for(provider=icc_providers;provider;provider=provider->next)if(
		provider->registered&&!provider->unregistering&&provider->dev&&provider->dev->status==DEVICE_STARTED&&
		provider->of_node_valid&&provider->of_fdt==tree&&provider->of_node==node
	)return provider;
	return NULL;
}

int icc_provider_onecell_xlate(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint){
	uint32_t id;
	if(unlikely(!provider||!args||!endpoint||!count||count!=provider->cells))return EINVAL;
	id=args[0];
	if(id>=provider->num_nodes||!provider->nodes||!provider->nodes[id])
		return ENODEV;
	endpoint->node=provider->nodes[id];
	if(count>1)endpoint->tag=args[1];
	return 0;
}

int icc_provider_register(icc_provider*provider){
	icc_provider*it;
	uint32_t cells;
	if(unlikely(!provider||!provider->dev||!provider->xlate||!provider->set))
		RET(EINVAL);
	if(!provider->of_node_valid){
		provider->of_fdt=of_node_get_fdt(&provider->dev->of);
		provider->of_node=provider->dev->of.node;
		provider->of_node_valid=provider->of_fdt&&provider->of_node>=0;
	}
	if(unlikely(!provider->of_node_valid))RET(ENODEV);
	if(of_read_u32(&provider->dev->of,"#interconnect-cells",&cells)==0){
		if(provider->cells&&provider->cells!=cells)RET(EINVAL);
		provider->cells=cells;
	}
	if(unlikely(!provider->cells||provider->cells>ARRAY_SIZE(((icc_endpoint*)0)->args)))
		RET(EINVAL);
	spinlock_lock(&icc_lock);
	for(it=icc_providers;it;it=it->next)
		if(it==provider||(it->of_node_valid&&it->of_fdt==provider->of_fdt&&it->of_node==provider->of_node))break;
	if(it){
		spinlock_unlock(&icc_lock);
		RET(EEXIST);
	}
	provider->next=icc_providers;
	icc_providers=provider;
	provider->registered=true;
	provider->unregistering=false;
	spinlock_unlock(&icc_lock);
	return 0;
}

int icc_provider_unregister(icc_provider*provider){
	icc_provider**at;
	if(unlikely(!provider))RET(EINVAL);
	spinlock_lock(&icc_lock);
	for(at=&icc_providers;*at&&*at!=provider;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&icc_lock);
		RET(ENOENT);
	}
	if(provider->users){
		spinlock_unlock(&icc_lock);
		RET(EBUSY);
	}
	provider->unregistering=true;
	*at=provider->next;
	provider->next=NULL;
	provider->registered=false;
	spinlock_unlock(&icc_lock);
	return 0;
}

static void icc_put_provider(icc_provider*provider){
	if(!provider)return;
	spinlock_lock(&icc_lock);
	if(provider->users)provider->users--;
	spinlock_unlock(&icc_lock);
}

static int icc_resolve_endpoint(const of_phandle_args*args,icc_endpoint*endpoint){
	icc_provider*provider;
	bool overflow=false;
	fdt tree;
	int r;
	if(unlikely(!args||!endpoint||args->args_count<0||args->args_count>(int)ARRAY_SIZE(endpoint->args)))return EINVAL;
	tree=of_node_get_fdt((of_node*)&args->node);
	spinlock_lock(&icc_lock);
	provider=icc_find_provider(tree,args->node.node);
	if(provider&&provider->users==UINT_MAX){
		overflow=true;
		provider=NULL;
	}
	else if(provider)provider->users++;
	spinlock_unlock(&icc_lock);
	if(!provider)return overflow?EOVERFLOW:EPROBE_DEFER;
	memzero(endpoint,sizeof(*endpoint));
	endpoint->provider=provider;
	endpoint->args_count=(unsigned)args->args_count;
	for(unsigned i=0;i<endpoint->args_count;i++)endpoint->args[i]=args->args[i];
	r=provider->xlate(provider,endpoint->args,endpoint->args_count,endpoint);
	if(r){
		icc_put_provider(provider);
		memzero(endpoint,sizeof(*endpoint));
	}
	return r;
}

/* An enabled provider node no driver matches will never register, so waiting for it is waiting forever. */
static bool icc_provider_unbound(const of_phandle_args*args){
	fdt tree=of_node_get_fdt((of_node*)&args->node);
	return tree&&fdt_is_enabled(tree,args->node.node)&&!driver_find_by_node(tree,args->node.node,NULL);
}

icc_path*icc_get_from_args(device*consumer,const of_phandle_args*source,const of_phandle_args*destination){
	icc_path*path;
	int r;
	if(!consumer||!source||!destination)EPRET(EINVAL);
	if(!(path=zalloc(sizeof(*path))))EPRET(ENOMEM);
	path->consumer=consumer;
	mutex_init(&path->lock,"icc-path");
	r=icc_resolve_endpoint(source,&path->source);
	if(!r)r=icc_resolve_endpoint(destination,&path->destination);
	if(r){
		icc_put_provider(path->source.provider);
		free(path);
		EPRET(r);
	}
	path->active=true;
	return path;
}

static icc_path*icc_get_internal(device*consumer,const char*name,unsigned requested_index,bool optional){
	of_phandle_args source;
	of_phandle_args destination;
	icc_path*path;
	of_node*deferred;
	fdt tree;
	int index=(int)requested_index,r;
	if(unlikely(!consumer||(tree=of_node_get_fdt(&consumer->of))==NULL))
		EPRET(EINVAL);
	if(name){
		index=fdt_stringlist_search(
			tree,consumer->of.node,"interconnect-names",name
		);
		if(index<0){
			if(optional){
				errno=0;
				return NULL;
			}
			EPRET(ENOENT);
		}
	}
	if(index<0||index>INT_MAX/2)EPRET(EOVERFLOW);
	r=of_parse_phandle_with_args(
		&consumer->of,"interconnects","#interconnect-cells",index*2,&source
	);
	if(r){
		if(optional&&(r==ENOENT||r==ENODEV)){
			errno=0;
			return NULL;
		}
		EPRET(r);
	}
	r=of_parse_phandle_with_args(
		&consumer->of,"interconnects","#interconnect-cells",index*2+1,&destination
	);
	if(r)EPRET(r);
	if(unlikely(!(path=zalloc(sizeof(*path)))))EPRET(ENOMEM);
	path->consumer=consumer;
	mutex_init(&path->lock,"icc-path");
	deferred=&source.node;
	r=icc_resolve_endpoint(&source,&path->source);
	if(!r){
		deferred=&destination.node;
		r=icc_resolve_endpoint(&destination,&path->destination);
	}
	if(!r){
		path->active=true;
		return path;
	}
	if((r==EPROBE_DEFER&&(icc_provider_unbound(&source)||icc_provider_unbound(&destination)))||r==ENOENT){
		dev_warn(
			consumer,"interconnect path %d %s, bandwidth stays as firmware set it",
			index,r==ENOENT?"names a node its provider does not model":"has no provider driver"
		);
		icc_put_provider(path->source.provider);
		path->source.provider=NULL;
		path->unmanaged=true;
		path->active=true;
		return path;
	}
	icc_put_provider(path->source.provider);
	free(path);
	if(r==EPROBE_DEFER)device_defer_supplier(consumer,deferred,"interconnects");
	EPRET(r);
}

icc_path*icc_get(device*consumer,const char*name){
	return icc_get_internal(consumer,name,0,false);
}

icc_path*icc_get_index(device*consumer,unsigned index){
	return icc_get_internal(consumer,NULL,index,false);
}

icc_path*icc_get_optional(device*consumer,const char*name){
	return icc_get_internal(consumer,name,0,true);
}

int icc_set_bw(icc_path*path,uint32_t average,uint32_t peak){
	icc_provider*provider;
	int r;
	if(path&&path->active&&path->unmanaged){
		path->average=average;
		path->peak=peak;
		return 0;
	}
	if(unlikely(!path||!path->active||!path->source.provider||!path->destination.provider))RET(EINVAL);
	if((r=mutex_lock(&path->lock))!=0)return r;
	provider=path->source.provider;
	if(unlikely(!provider->registered||provider->unregistering))r=ENODEV;
	else r=provider->set(
		provider,path,&path->source,&path->destination,average,peak,false
	);
	if(!r){
		path->average=average;
		path->peak=peak;
	}
	mutex_unlock(&path->lock);
	return r;
}

int icc_get_bw(icc_path*path,uint32_t*average,uint32_t*peak){
	int r;
	if(!path||!average||!peak)return EINVAL;
	if((r=mutex_lock(&path->lock)))return r;
	if(!path->active)r=ENODEV;
	else if(path->unmanaged)r=ENOTSUP;
	else *average=path->average,*peak=path->peak;
	mutex_unlock(&path->lock);
	return r;
}

int icc_set_tag(icc_path*path,uint32_t tag){
	int r;
	if(unlikely(!path||!path->active))RET(EINVAL);
	if((r=mutex_lock(&path->lock))!=0)return r;
	path->source.tag=tag;
	path->destination.tag=tag;
	mutex_unlock(&path->lock);
	return 0;
}

void icc_put(icc_path*path){
	if(!path)return;
	(void)mutex_lock_uninterruptible(&path->lock);
	if(path->active&&(path->average||path->peak)&&path->source.provider&&path->source.provider->registered){
		int r=path->source.provider->set(
			path->source.provider,path,&path->source,&path->destination,0,0,true
		);
		if(r)dev_warn(
			path->consumer,"failed to release interconnect vote: %s",strerror(r)
		);
	}
	path->active=false;
	mutex_unlock(&path->lock);
	icc_put_provider(path->destination.provider);
	icc_put_provider(path->source.provider);
	free(path);
}
