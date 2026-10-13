/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic ADC provider and Device Tree consumer framework. */

#include<defines.h>
#include<assert.h>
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
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/sensors/adc.h>

static spinlock adc_lock=spinlock_initiator;
static adc_device*adc_devices;

int adc_device_register(adc_device*adc){
	adc_device*it;
	bool invalid=!adc||!adc->name||!adc->name[0]||!adc->dev||!adc->ops;
	if(!invalid)invalid=!adc->ops->read_raw||!adc->channels||!adc->resolution||adc->resolution>32;
	if(unlikely(invalid))RET(EINVAL);
	spinlock_lock(&adc_lock);
	for(it=adc_devices;it;it=it->next){
		bool duplicate=it==adc||it->dev==adc->dev||strcmp(it->name,adc->name)==0;
		if(duplicate)break;
	}
	if(it){
		spinlock_unlock(&adc_lock);
		RET(EEXIST);
	}
	adc->next=adc_devices;
	adc_devices=adc;
	adc->registered=true;
	spinlock_unlock(&adc_lock);
	return 0;
}

int adc_device_unregister(adc_device*adc){
	adc_device**at;
	if(unlikely(!adc))RET(EINVAL);
	spinlock_lock(&adc_lock);
	for(at=&adc_devices;*at&&*at!=adc;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&adc_lock);
		RET(ENOENT);
	}
	if(adc->users){
		spinlock_unlock(&adc_lock);
		RET(EBUSY);
	}
	adc->unregistering=true;
	*at=adc->next;
	adc->next=NULL;
	adc->registered=false;
	adc->unregistering=false;
	spinlock_unlock(&adc_lock);
	return 0;
}

static adc_channel*adc_acquire(device*consumer,of_node*node,unsigned index){
	adc_device*adc;
	adc_channel*channel;
	device*provider;
	fdt tree;
	int r=0;
	if(unlikely(!consumer||!node))EPRET(EINVAL);
	tree=of_node_get_fdt(node);
	provider=device_find_by_node(tree,node->node);
	spinlock_lock(&adc_lock);
	for(adc=adc_devices;adc;adc=adc->next)
		if(adc->registered&&!adc->unregistering&&adc->dev==provider&&adc->dev->status==DEVICE_STARTED)break;
	if(adc){
		if(adc->users==UINT_MAX){
			adc=NULL;
			r=EOVERFLOW;
		}
		else adc->users++;
	}
	spinlock_unlock(&adc_lock);
	if(!adc)EPRET(r==EOVERFLOW?r:EPROBE_DEFER);
	if(index>=adc->channels){
		spinlock_lock(&adc_lock);
		adc->users--;
		spinlock_unlock(&adc_lock);
		EPRET(ERANGE);
	}
	if(unlikely(!(channel=zalloc(sizeof(*channel))))){
		spinlock_lock(&adc_lock);
		adc->users--;
		spinlock_unlock(&adc_lock);
		EPRET(ENOMEM);
	}
	channel->adc=adc;
	channel->consumer=consumer;
	channel->channel=index;
	return channel;
}

static adc_channel*adc_get_internal(
	device*consumer,const char*name,unsigned index
){
	of_phandle_args args;
	fdt tree;
	int r;
	if(unlikely(!consumer))EPRET(EINVAL);
	if(name){
		tree=of_node_get_fdt(&consumer->of);
		if(!tree)EPRET(ENODEV);
		r=fdt_stringlist_search(tree,consumer->of.node,"io-channel-names",name);
		if(r<0)EPRET(ENOENT);
		index=(unsigned)r;
	}
	if(index>INT_MAX)EPRET(EOVERFLOW);
	r=of_parse_phandle_with_args(&consumer->of,"io-channels","#io-channel-cells",(int)index,&args);
	if(r)EPRET(r);
	if(unlikely(args.args_count!=1))EPRET(EINVAL);
	return adc_acquire(consumer,&args.node,args.args[0]);
}

adc_channel*adc_get(device*consumer,const char*name){
	return adc_get_internal(consumer,name,0);
}

adc_channel*adc_get_index(device*consumer,unsigned index){
	return adc_get_internal(consumer,NULL,index);
}

adc_channel*adc_get_phandle(device*consumer,const char*property,unsigned channel){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!property||!*property))EPRET(EINVAL);
	if((r=of_parse_phandle_with_fixed_args(&consumer->of,property,0,0,&args))!=0)EPRET(r);
	return adc_acquire(consumer,&args.node,channel);
}

void adc_put(adc_channel*channel){
	if(!channel)return;
	spinlock_lock(&adc_lock);
	if(channel->adc&&channel->adc->users)channel->adc->users--;
	spinlock_unlock(&adc_lock);
	channel->adc=NULL;
	channel->consumer=NULL;
	free(channel);
}

int adc_read_raw(adc_channel*channel,uint32_t*value){
	if(unlikely(!channel||!value||!channel->adc||!channel->adc->registered||channel->channel>=channel->adc->channels))RET(EINVAL);
	return channel->adc->ops->read_raw(channel->adc,channel->channel,value);
}

int adc_read_uv(adc_channel*channel,uint32_t*value){
	uint64_t full_scale,uv;
	uint32_t raw;
	int processed;
	int r;
	if(unlikely(!channel||!channel->adc||!value||!channel->adc->ops||!channel->adc->registered))RET(EINVAL);
	if(channel->adc->ops->read_processed){
		if((r=channel->adc->ops->read_processed(channel->adc,channel->channel,&processed))!=0)return r;
		if(processed<0)RET(ERANGE);
		*value=(uint32_t)processed;
		return 0;
	}
	if(!channel->adc->reference_uv)RET(EINVAL);
	if((r=adc_read_raw(channel,&raw))!=0)return r;
	full_scale=channel->adc->resolution==32?UINT32_MAX:
		(UINT64_C(1)<<channel->adc->resolution)-1U;
	uv=((uint64_t)raw*channel->adc->reference_uv+full_scale/2U)/full_scale;
	*value=uv>UINT32_MAX?UINT32_MAX:(uint32_t)uv;
	return 0;
}

int adc_read_processed(adc_channel*channel,int*value){
	uint32_t uv;
	int r;
	if(unlikely(!channel||!value||!channel->adc||!channel->adc->registered))RET(EINVAL);
	if(channel->adc->ops->read_processed)
		return channel->adc->ops->read_processed(channel->adc,channel->channel,value);
	if((r=adc_read_uv(channel,&uv))!=0)return r;
	if(uv>INT_MAX)RET(ERANGE);
	*value=(int)uv;
	return 0;
}

int adc_get_type(adc_channel*channel,adc_channel_type*type){
	if(unlikely(!channel||!type||!channel->adc||!channel->adc->registered))RET(EINVAL);
	if(channel->adc->ops&&channel->adc->ops->get_type)
		return channel->adc->ops->get_type(channel->adc,channel->channel,type);
	*type=ADC_CHANNEL_VOLTAGE;
	return 0;
}
