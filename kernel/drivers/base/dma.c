/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/cache.h>
#include<kernel/memory.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<platform.h>

static spinlock dma_devices_lock=spinlock_initiator;
static dma_device*dma_devices;

static dma_chan*dma_claim_chan(dma_device*engine,dma_chan*chan){
	if(unlikely(!engine||!chan||chan->device!=engine||!engine->registered))return NULL;
	spinlock_lock(&dma_devices_lock);
	if(chan->allocated){
		spinlock_unlock(&dma_devices_lock);
		return NULL;
	}
	chan->allocated=true;
	spinlock_unlock(&dma_devices_lock);
	if(engine->ops->alloc_chan_resources&&
		engine->ops->alloc_chan_resources(chan)!=0){
		spinlock_lock(&dma_devices_lock);
		chan->allocated=false;
		spinlock_unlock(&dma_devices_lock);
		return NULL;
	}
	return chan;
}

/*
 * Probe runs with the device lock held, so this has to use the unlocked
 * accessor: taking dev->lock again here would deadlock the first driver
 * that allocates DMA memory from its own probe.
 */
bool dma_is_coherent(device*dev){
	fdt tree;
	int node,len;
	if(unlikely(!dev||(tree=device_get_fdt_locked(dev))==NULL))return false;
	node=dev->of.node;
	while(node>=0){
		if(fdt_getprop(tree,node,"dma-coherent",&len))return true;
		node=fdt_parent_offset(tree,node);
	}
	return false;
}

static void dma_for_device(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)){
		mem_barrier();
		return;
	}
	switch(dir){
		case DMA_TO_DEVICE:cache_wb_data(cpu,size);break;
		case DMA_FROM_DEVICE:
		case DMA_BIDIRECTIONAL:cache_wb_inv_data(cpu,size);break;
	}
}

static void dma_for_cpu(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)){
		mem_barrier();
		return;
	}
	if(dir==DMA_FROM_DEVICE||dir==DMA_BIDIRECTIONAL)
		cache_inv_data(cpu,size);
	else mem_barrier();
}

void*dma_alloc_coherent(device*dev,size_t size,dma_addr_t*dma){
	void*cpu;
	uintn_t phys;
	if(dma)*dma=UINT64_MAX;
	if(unlikely(!dma||size==0||size>SIZE_MAX-(PAGE_SIZE-1)))return NULL;
	if(unlikely(!(cpu=mm_mem_alloc_align(PAGE_SIZE,round_up(size,PAGE_SIZE)))))return NULL;
	memzero(cpu,round_up(size,PAGE_SIZE));
	phys=mm_virt_to_phys((uintn_t)cpu);
	if(unlikely(phys==UINTN_MAX)){
		mm_mem_free(cpu);
		return NULL;
	}
	*dma=(dma_addr_t)phys;
	dma_for_device(dev,cpu,size,DMA_BIDIRECTIONAL);
	return cpu;
}

void dma_free_coherent(device*dev,size_t size,void*cpu,dma_addr_t dma){
	(void)dma;
	if(unlikely(!cpu))return;
	dma_for_cpu(dev,cpu,size,DMA_BIDIRECTIONAL);
	mm_mem_free(cpu);
}

dma_addr_t dma_map_single(device*dev,void*cpu,size_t size,dma_direction dir){
	uintn_t phys;
	if(unlikely(!cpu||size==0))return UINT64_MAX;
	phys=mm_virt_to_phys((uintn_t)cpu);
	if(unlikely(phys==UINTN_MAX))return UINT64_MAX;
	dma_for_device(dev,cpu,size,dir);
	return (dma_addr_t)phys;
}

void dma_unmap_single(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	dma_sync_single_for_cpu(dev,dma,size,dir);
}

void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_cpu(dev,(void*)cpu,size,dir);
}

void dma_sync_single_for_device(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_device(dev,(void*)cpu,size,dir);
}

int dma_register_device(dma_device*engine){
	dma_device*it;
	unsigned i;
	if(unlikely(!engine||!engine->name||!engine->name[0]||!engine->ops||
		!engine->channels||!engine->channel_count))RET(EINVAL);
	spinlock_lock(&dma_devices_lock);
	for(it=dma_devices;it;it=it->next)if(it==engine||
		(it->name&&strcmp(it->name,engine->name)==0)){
		spinlock_unlock(&dma_devices_lock);RET(EEXIST);
	}
	spinlock_init(&engine->lock);
	engine->next_cookie=1;
	for(i=0;i<engine->channel_count;i++){
		engine->channels[i].device=engine;
		engine->channels[i].id=i;
		engine->channels[i].allocated=false;
		engine->channels[i].request=UINT32_MAX;
	}
	engine->next=dma_devices;
	dma_devices=engine;
	engine->registered=true;
	spinlock_unlock(&dma_devices_lock);
	return 0;
}

int dma_unregister_device(dma_device*engine){
	dma_device**at;
	unsigned i;
	if(unlikely(!engine))RET(EINVAL);
	spinlock_lock(&dma_devices_lock);
	for(at=&dma_devices;*at&&*at!=engine;at=&(*at)->next);
	if(!*at){spinlock_unlock(&dma_devices_lock);RET(ENOENT);}
	for(i=0;i<engine->channel_count;i++)if(engine->channels[i].allocated){
		spinlock_unlock(&dma_devices_lock);RET(EBUSY);
	}
	*at=engine->next,engine->next=NULL,engine->registered=false;
	spinlock_unlock(&dma_devices_lock);
	return 0;
}

dma_chan*dma_request_chan(device*consumer,const char*name){
	dma_device*engine;
	dma_chan*chan;
	of_phandle_args args;
	device*provider;
	unsigned i;
	if(consumer){
		int r=name?of_parse_phandle_with_args_by_name(&consumer->of,
			"dmas","#dma-cells","dma-names",name,&args):
			of_parse_phandle_with_args(&consumer->of,"dmas","#dma-cells",0,&args);
		if(!r){
			provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
			if(!provider||provider->status!=DEVICE_STARTED)return NULL;
			spinlock_lock(&dma_devices_lock);
			for(engine=dma_devices;engine;engine=engine->next)
				if(engine->registered&&engine->dev==provider)break;
			spinlock_unlock(&dma_devices_lock);
			if(!engine)return NULL;
			chan=engine->of_xlate?engine->of_xlate(engine,args.args,
				(unsigned)args.args_count):NULL;
			if(chan&&chan->device==engine&&!chan->allocated){
				chan->request=args.args_count?args.args[0]:UINT32_MAX;
				if((chan=dma_claim_chan(engine,chan)))return chan;
			}
			/* Providers without an xlate method use the first available
			 * channel; the DT request ID is retained for provider setup. */
			for(i=0;i<engine->channel_count;i++){
				chan=&engine->channels[i];
				if(chan->allocated)continue;
				chan->request=args.args_count?args.args[0]:UINT32_MAX;
				if((chan=dma_claim_chan(engine,chan)))return chan;
			}
			return NULL;
		}
	}
	spinlock_lock(&dma_devices_lock);
	for(engine=dma_devices;engine;engine=engine->next){
		if(!engine->registered)continue;
		for(i=0;i<engine->channel_count;i++)
			if(!engine->channels[i].allocated&&(!name||
				(engine->channels[i].name&&strcmp(name,engine->channels[i].name)==0))){
				chan=&engine->channels[i];
				spinlock_unlock(&dma_devices_lock);
				return dma_claim_chan(engine,chan);
			}
	}
	spinlock_unlock(&dma_devices_lock);
	return NULL;
}

void dma_release_chan(dma_chan*chan){
	dma_device*engine;
	if(!chan||(engine=chan->device)==NULL)return;
	if(engine->ops&&engine->ops->free_chan_resources)
		engine->ops->free_chan_resources(chan);
	spinlock_lock(&dma_devices_lock);
	chan->allocated=false;
	chan->request=UINT32_MAX;
	spinlock_unlock(&dma_devices_lock);
}

dma_async_tx_descriptor*dmaengine_prep_memcpy(dma_chan*chan,
	dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags){
	dma_device*engine;
	if(unlikely(!chan||!chan->allocated||!(engine=chan->device)||
		!engine->ops||!engine->ops->prep_memcpy))return NULL;
	return engine->ops->prep_memcpy(chan,dst,src,len,flags);
}

dma_cookie_t dmaengine_submit(dma_async_tx_descriptor*tx){
	dma_device*engine;
	dma_cookie_t cookie;
	if(unlikely(!tx||!(engine=tx->chan?tx->chan->device:NULL)||
		!engine->ops))return DMA_COOKIE_INVALID;
	if(engine->ops->tx_submit)return engine->ops->tx_submit(tx);
	spinlock_lock(&engine->lock);
	cookie=engine->next_cookie++?:engine->next_cookie++;
	spinlock_unlock(&engine->lock);
	tx->cookie=cookie;
	return cookie;
}

void dma_async_issue_pending(dma_chan*chan){
	if(chan&&chan->device&&chan->device->ops&&
		chan->device->ops->issue_pending)chan->device->ops->issue_pending(chan);
}

int dmaengine_terminate_all(dma_chan*chan){
	if(unlikely(!chan||!chan->device||!chan->device->ops||
		!chan->device->ops->terminate_all))RET(ENOTSUP);
	return chan->device->ops->terminate_all(chan);
}
