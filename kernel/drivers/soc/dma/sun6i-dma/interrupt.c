/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A31 and later DMA interrupt handling and OF translation. */

#include "sun6i-dma.h"

bool sun6i_dma_irq_handler(unsigned irq,void*arg){
	sun6i_dma*d=arg;
	sun6i_dma_desc*done=NULL;
	sun6i_dma_desc*tail=NULL;
	sun6i_callback cyclic[SUN6I_MAX_PCHANS];
	unsigned callbacks=0;
	uint32_t status[SUN6I_MAX_PCHANS/SUN6I_IRQ_CHANNELS]={0};
	uintn_t flags;
	bool handled=false;
	(void)irq;
	if(!d)return false;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->removing){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return false;
	}
	for(unsigned group=0;group<d->irq_groups;group++){
		status[group]=sun6i_read(d,SUN6I_IRQ_STATUS(group));
		if(status[group]){
			sun6i_write(d,SUN6I_IRQ_STATUS(group),status[group]);
			handled=true;
		}
	}
	if(!handled){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return false;
	}
	for(unsigned id=0;id<d->pchan_count;id++){
		unsigned group=id/SUN6I_IRQ_CHANNELS;
		unsigned shift=(id%SUN6I_IRQ_CHANNELS)*SUN6I_IRQ_WIDTH;
		uint32_t event=(status[group]>>shift)&7U;
		sun6i_dma_chan*state=d->pchans[id].owner;
		sun6i_dma_desc*desc=state?state->active:NULL;
		if(!event||!desc)continue;
		if(desc->cyclic){
			if((event&SUN6I_IRQ_PACKAGE)&&desc->tx.callback&&callbacks<ARRAY_SIZE(cyclic))
				cyclic[callbacks++]=(sun6i_callback){desc->tx.callback,desc->tx.callback_param};
			continue;
		}
		if(!(event&SUN6I_IRQ_QUEUE))continue;
		state->active=NULL;
		sun6i_release_pchan_locked(d,id);
		sun6i_record_locked(state,desc,DMA_TX_COMPLETE,0);
		sun6i_desc_append(&done,&tail,desc);
		sun6i_ready_add_locked(d,state);
	}
	sun6i_schedule_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	for(unsigned i=0;i<callbacks;i++)cyclic[i].callback(cyclic[i].parameter);
	sun6i_retire_list(d,done,true);
	return true;
}

dma_chan*sun6i_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	sun6i_dma*d=container_of(engine,sun6i_dma,engine);
	if(count!=1U||args[0]>d->max_request||args[0]>d->cfg->max_drq)return NULL;
	for(unsigned i=0;i<engine->channel_count;i++)
		if(!engine->channels[i].allocated)return &engine->channels[i];
	return NULL;
}

void sun6i_mask_hardware(sun6i_dma*d){
	if(!d||!d->base)return;
	for(unsigned group=0;group<d->irq_groups;group++){
		sun6i_write(d,SUN6I_IRQ_ENABLE(group),0);
		sun6i_write(d,SUN6I_IRQ_STATUS(group),UINT32_MAX);
	}
	for(unsigned i=0;i<d->pchan_count;i++){
		sun6i_chan_write(d,i,SUN6I_CHAN_ENABLE,0);
		sun6i_chan_write(d,i,SUN6I_CHAN_PAUSE,0);
	}
}
