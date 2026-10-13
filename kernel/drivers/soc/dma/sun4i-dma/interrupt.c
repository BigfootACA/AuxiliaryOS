/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A10 and suniv DMA interrupt handling and OF translation. */

#include "sun4i-dma.h"

bool sun4i_irq_handler(unsigned irq,void*arg){
	sun4i_dma*d=arg;
	sun4i_dma_desc*done=NULL;
	sun4i_dma_desc*tail=NULL;
	sun4i_callback callbacks[SUN4I_MAX_PCHANS];
	unsigned callback_count=0;
	uint32_t pending;
	uintn_t flags;
	(void)irq;
	if(!d)return false;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->removing){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return false;
	}
	pending=sun4i_read(d,SUN4I_IRQ_STATUS);
	if(!pending){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return false;
	}
	sun4i_write(d,SUN4I_IRQ_STATUS,pending);
	for(unsigned id=0;id<d->pchan_count;id++){
		sun4i_dma_chan*state;
		sun4i_dma_desc*desc;
		sun4i_dma_segment*segment;
		if(!(pending&BIT(id*2U+1U))||!(state=d->pchans[id].owner)||!(desc=state->active))continue;
		segment=&desc->segments[desc->index];
		desc->index++;
		if(desc->cyclic){
			if(desc->index==desc->count)desc->index=0;
			if(segment->period_end&&desc->tx.callback&&callback_count<ARRAY_SIZE(callbacks))
				callbacks[callback_count++]=(sun4i_callback){desc->tx.callback,desc->tx.callback_param};
			sun4i_program_locked(d,state);
		}else if(desc->index<desc->count)sun4i_program_locked(d,state);
		else{
			state->active=NULL;
			sun4i_release_pchan_locked(d,id);
			sun4i_record_locked(state,desc,DMA_TX_COMPLETE,0);
			sun4i_desc_append(&done,&tail,desc);
			sun4i_ready_add_locked(d,state);
		}
	}
	sun4i_schedule_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	for(unsigned i=0;i<callback_count;i++)
		callbacks[i].callback(callbacks[i].parameter);
	sun4i_free_list(done,true);
	return true;
}

dma_chan*sun4i_xlate(dma_device*engine,const uint32_t*args,unsigned count){
	sun4i_dma*d=container_of(engine,sun4i_dma,engine);
	bool dedicated;
	if(count!=2U||args[0]>1U)return NULL;
	dedicated=args[0]!=0;
	if((dedicated&&args[1]>=d->cfg->ddma_limit)||(!dedicated&&args[1]>=d->cfg->ndma_limit))return NULL;
	for(unsigned i=0;i<engine->channel_count;i++)if(!engine->channels[i].allocated){
		sun4i_dma_chan*state=&d->vchans[i];
		state->dedicated=dedicated;
		state->endpoint=args[1];
		state->translated=true;
		return &engine->channels[i];
	}
	return NULL;
}

void sun4i_mask_hardware(sun4i_dma*d){
	if(!d||!d->base)return;
	sun4i_write(d,SUN4I_IRQ_ENABLE,0);
	sun4i_write(d,SUN4I_IRQ_STATUS,UINT32_MAX);
	for(unsigned i=0;i<d->pchan_count;i++)
		sun4i_pchan_write(d,i,SUN4I_CHAN_CFG,0);
}
