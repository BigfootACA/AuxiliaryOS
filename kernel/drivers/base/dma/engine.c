/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "dma-private.h"

static dma_chan*dma_claim_chan(dma_device*engine,dma_chan*chan){
	if(unlikely(!engine||!chan||chan->device!=engine||!engine->registered))return NULL;
	spinlock_lock(&dma_devices_lock);
	if(chan->allocated){
		spinlock_unlock(&dma_devices_lock);
		return NULL;
	}
	chan->allocated=true;
	spinlock_unlock(&dma_devices_lock);
	if(engine->ops->alloc_chan_resources&&engine->ops->alloc_chan_resources(chan)!=0){
		spinlock_lock(&dma_devices_lock);
		chan->allocated=false;
		spinlock_unlock(&dma_devices_lock);
		return NULL;
	}
	return chan;
}

int dma_unregister_device(dma_device*engine){
	dma_device**at;
	unsigned i;
	if(unlikely(!engine))RET(EINVAL);
	spinlock_lock(&dma_devices_lock);
	for(at=&dma_devices;*at&&*at!=engine;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&dma_devices_lock);
		RET(ENOENT);
	}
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
		int r;
		if(name)r=of_parse_phandle_with_args_by_name(
			&consumer->of,"dmas","#dma-cells","dma-names",name,&args
		);
		else r=of_parse_phandle_with_args(
			&consumer->of,"dmas","#dma-cells",0,&args
		);
		if(!r){
			provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
			if(!provider||provider->status!=DEVICE_STARTED)return NULL;
			spinlock_lock(&dma_devices_lock);
			for(engine=dma_devices;engine;engine=engine->next)
				if(engine->registered&&engine->dev==provider)break;
			spinlock_unlock(&dma_devices_lock);
			if(!engine)return NULL;
			if(engine->of_xlate){
				chan=engine->of_xlate(
					engine,args.args,(unsigned)args.args_count
				);
				if(!chan||chan->device!=engine||chan->allocated)return NULL;
				chan->request=args.args_count?args.args[0]:UINT32_MAX;
				return dma_claim_chan(engine,chan);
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

dma_async_tx_descriptor*dmaengine_prep_memcpy(
	dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags
){
	dma_device*engine;
	if(unlikely(!chan||!chan->allocated||!(engine=chan->device)||!engine->ops||!engine->ops->prep_memcpy))return NULL;
	return engine->ops->prep_memcpy(chan,dst,src,len,flags);
}

int dmaengine_slave_config(dma_chan*chan,const dma_slave_config*config){
	dma_device*engine;
	if(unlikely(!chan||!chan->allocated||!config||!(engine=chan->device)||!engine->ops||!engine->ops->config))
		RET(ENOTSUP);
	if(config->direction!=DMA_TRANS_NONE&&config->direction!=DMA_MEM_TO_DEV&&config->direction!=DMA_DEV_TO_MEM&&config->direction!=DMA_DEV_TO_DEV)RET(EINVAL);
	return engine->ops->config(chan,config);
}

dma_async_tx_descriptor*dmaengine_prep_slave_sg(
	dma_chan*chan,const dma_sg*sg,unsigned sg_len,
	dma_transfer_direction direction,unsigned flags
	){
	dma_device*engine;
	bool invalid;
	invalid=!chan||!chan->allocated||!sg||!sg_len;
	if(!invalid)invalid=direction!=DMA_MEM_TO_DEV&&direction!=DMA_DEV_TO_MEM&&direction!=DMA_DEV_TO_DEV;
	if(!invalid)invalid=(engine=chan->device)==NULL||!engine->ops||!engine->ops->prep_slave_sg;
	if(unlikely(invalid))return NULL;
	for(unsigned i=0;i<sg_len;i++)if(!sg[i].len)return NULL;
	return engine->ops->prep_slave_sg(chan,sg,sg_len,direction,flags);
}

dma_async_tx_descriptor*dmaengine_prep_dma_cyclic(
	dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,
	dma_transfer_direction direction,unsigned flags
	){
	dma_device*engine;
	bool invalid;
	invalid=!chan||!chan->allocated||!length||!period||length%period;
	if(!invalid)invalid=direction!=DMA_MEM_TO_DEV&&direction!=DMA_DEV_TO_MEM;
	if(!invalid)invalid=(engine=chan->device)==NULL||!engine->ops||!engine->ops->prep_dma_cyclic;
	if(unlikely(invalid))return NULL;
	return engine->ops->prep_dma_cyclic(
		chan,buffer,length,period,direction,flags
	);
}

int dmaengine_desc_free(dma_async_tx_descriptor*tx){
	dma_device*engine;
	if(unlikely(!tx||!tx->chan))RET(EINVAL);
	if(unlikely(tx->cookie!=DMA_COOKIE_INVALID))RET(EBUSY);
	if(unlikely(!(engine=tx->chan->device)||!engine->ops||!engine->ops->free_descriptor))RET(ENOTSUP);
	return engine->ops->free_descriptor(tx);
}

dma_cookie_t dmaengine_submit(dma_async_tx_descriptor*tx){
	dma_device*engine;
	dma_cookie_t cookie;
	if(unlikely(!tx||!(engine=tx->chan?tx->chan->device:NULL)||!engine->ops))return DMA_COOKIE_INVALID;
	if(engine->ops->tx_submit)return engine->ops->tx_submit(tx);
	spinlock_lock(&engine->lock);
	cookie=engine->next_cookie++?:engine->next_cookie++;
	spinlock_unlock(&engine->lock);
	tx->cookie=cookie;
	return cookie;
}

void dma_async_issue_pending(dma_chan*chan){
	if(chan&&chan->device&&chan->device->ops&&chan->device->ops->issue_pending)chan->device->ops->issue_pending(chan);
}

int dmaengine_terminate_all(dma_chan*chan){
	if(unlikely(!chan||!chan->device||!chan->device->ops||!chan->device->ops->terminate_all))RET(ENOTSUP);
	return chan->device->ops->terminate_all(chan);
}

int dmaengine_pause(dma_chan*chan){
	if(unlikely(!chan||!chan->device||!chan->device->ops||!chan->device->ops->pause))RET(ENOTSUP);
	return chan->device->ops->pause(chan);
}

int dmaengine_resume(dma_chan*chan){
	if(unlikely(!chan||!chan->device||!chan->device->ops||!chan->device->ops->resume))RET(ENOTSUP);
	return chan->device->ops->resume(chan);
}

dma_status dmaengine_tx_status(
	dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state
){
	if(state)memzero(state,sizeof(*state));
	if(unlikely(!chan||!cookie||!chan->device||!chan->device->ops||!chan->device->ops->tx_status))return DMA_TX_UNKNOWN;
	return chan->device->ops->tx_status(chan,cookie,state);
}
