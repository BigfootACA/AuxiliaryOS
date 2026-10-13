/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A10 and suniv DMA channel scheduling and state tracking. */

#include "sun4i-dma.h"

void sun4i_ready_add_locked(sun4i_dma*d,sun4i_dma_chan*state){
	if(state->ready||state->paused||state->pchan!=UINT_MAX||(!state->active&&!state->pending_head)||d->removing)return;
	state->ready=true;
	state->ready_next=NULL;
	if(d->ready_tail)d->ready_tail->ready_next=state;
	else d->ready_head=state;
	d->ready_tail=state;
}

static void sun4i_ready_remove_locked(sun4i_dma*d,sun4i_dma_chan*state){
	sun4i_dma_chan**at;
	if(!state->ready)return;
	for(at=&d->ready_head;*at&&*at!=state;at=&(*at)->ready_next);
	if(*at){
		*at=state->ready_next;
		if(d->ready_tail==state){
			d->ready_tail=NULL;
			for(sun4i_dma_chan*it=d->ready_head;it;it=it->ready_next)
				d->ready_tail=it;
		}
	}
	state->ready=false;
	state->ready_next=NULL;
}

static sun4i_dma_chan*sun4i_ready_take_locked(sun4i_dma*d,bool dedicated){
	sun4i_dma_chan**at;
	for(at=&d->ready_head;*at;at=&(*at)->ready_next)
		if((*at)->dedicated==dedicated)break;
	if(*at){
		sun4i_dma_chan*state=*at;
		*at=state->ready_next;
		if(d->ready_tail==state){
			d->ready_tail=NULL;
			for(sun4i_dma_chan*it=d->ready_head;it;it=it->ready_next)
				d->ready_tail=it;
		}
		state->ready=false;
		state->ready_next=NULL;
		return state;
	}
	return NULL;
}

static void sun4i_set_irq_locked(sun4i_dma*d,unsigned id,bool enabled){
	uint32_t mask=UINT32_C(3)<<(id*2U);
	uint32_t value=sun4i_read(d,SUN4I_IRQ_ENABLE)&~mask;
	if(enabled)value|=BIT(id*2U+1U);
	sun4i_write(d,SUN4I_IRQ_ENABLE,value);
}

void sun4i_program_locked(sun4i_dma*d,sun4i_dma_chan*state){
	sun4i_dma_desc*desc=state->active;
	sun4i_dma_segment*segment=&desc->segments[desc->index];
	dma_addr_t src=segment->src;
	dma_addr_t dst=segment->dst;
	size_t length=segment->length;
	uint32_t cfg=segment->cfg;
	uint32_t para=segment->para;
	unsigned id=state->pchan;
	if(state->resume_valid){
		src=state->resume_src;
		dst=state->resume_dst;
		length=state->resume_length;
		cfg=state->resume_cfg;
		para=state->resume_para;
		state->resume_valid=false;
	}
	sun4i_pchan_write(d,id,SUN4I_CHAN_CFG,0);
	sun4i_write(d,SUN4I_IRQ_STATUS,UINT32_C(3)<<(id*2U));
	sun4i_set_irq_locked(d,id,true);
	sun4i_pchan_write(d,id,SUN4I_CHAN_SRC,(uint32_t)src);
	sun4i_pchan_write(d,id,SUN4I_CHAN_DST,(uint32_t)dst);
	sun4i_pchan_write(d,id,SUN4I_CHAN_COUNT,(uint32_t)length);
	if(d->pchans[id].dedicated)
		sun4i_pchan_write(d,id,SUN4I_DDMA_PARA,para);
	mem_barrier();
	sun4i_pchan_write(d,id,SUN4I_CHAN_CFG,cfg);
}

static bool sun4i_start_locked(sun4i_dma*d,unsigned id,sun4i_dma_chan*state){
	if(!state->active)state->active=sun4i_desc_pop(&state->pending_head,&state->pending_tail);
	if(!state->active)return false;
	state->pchan=id,d->pchans[id].owner=state;
	sun4i_program_locked(d,state);
	return true;
}

void sun4i_release_pchan_locked(sun4i_dma*d,unsigned id){
	sun4i_dma_chan*state=d->pchans[id].owner;
	sun4i_pchan_write(d,id,SUN4I_CHAN_CFG,0);
	sun4i_set_irq_locked(d,id,false);
	sun4i_write(d,SUN4I_IRQ_STATUS,UINT32_C(3)<<(id*2U));
	d->pchans[id].owner=NULL;
	if(state)state->pchan=UINT_MAX;
}

void sun4i_schedule_locked(sun4i_dma*d){
	if(d->removing)return;
	for(unsigned id=0;id<d->pchan_count;id++){
		sun4i_dma_chan*state;
		if(d->pchans[id].owner)continue;
		state=sun4i_ready_take_locked(d,d->pchans[id].dedicated);
		if(!state)continue;
		if(!sun4i_start_locked(d,id,state))sun4i_ready_add_locked(d,state);
	}
}

void sun4i_record_locked(sun4i_dma_chan*state,sun4i_dma_desc*desc,dma_status status,size_t residue){
	sun4i_dma_history*entry=&state->history[state->history_next];
	entry->cookie=desc->tx.cookie;
	entry->status=status;
	entry->residue=MIN(residue,desc->total);
	entry->transferred=desc->total-entry->residue;
	state->history_next=(state->history_next+1U)%SUN4I_STATUS_HISTORY;
	if(state->history_count<SUN4I_STATUS_HISTORY)state->history_count++;
}

static size_t sun4i_active_residue_locked(sun4i_dma_chan*state){
	sun4i_dma_desc*desc=state->active;
	size_t residue=0;
	if(!desc)return 0;
	if(state->pchan!=UINT_MAX){
		uint32_t count=sun4i_pchan_read(state->controller,state->pchan,SUN4I_CHAN_COUNT);
		residue=MIN((size_t)count,desc->segments[desc->index].length);
	}else if(state->resume_valid)residue=state->resume_length;
	else residue=desc->segments[desc->index].length;
	for(unsigned i=desc->index+1U;i<desc->count;i++){
		if(desc->segments[i].length>SIZE_MAX-residue)return desc->total;
		residue+=desc->segments[i].length;
	}
	return MIN(residue,desc->total);
}

static dma_cookie_t sun4i_submit(dma_async_tx_descriptor*tx){
	sun4i_dma_chan*state=tx&&tx->chan?sun4i_channel(tx->chan):NULL;
	sun4i_dma_desc*desc=(sun4i_dma_desc*)tx;
	sun4i_dma*d;
	dma_cookie_t cookie;
	uintn_t flags;
	if(!state||!(d=state->controller)||tx->cookie||desc->next)return DMA_COOKIE_INVALID;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->removing){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return DMA_COOKIE_INVALID;
	}
	spinlock_lock(&d->engine.lock);
	cookie=d->engine.next_cookie;
	if(cookie)d->engine.next_cookie=cookie==UINT64_MAX?1U:cookie+1U;
	spinlock_unlock(&d->engine.lock);
	if(!cookie){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return DMA_COOKIE_INVALID;
	}
	tx->cookie=cookie;
	sun4i_desc_append(&state->pending_head,&state->pending_tail,desc);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return cookie;
}

static void sun4i_issue_pending(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	uintn_t flags;
	if(!state)return;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	sun4i_ready_add_locked(state->controller,state);
	sun4i_schedule_locked(state->controller);
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
}

static int sun4i_pause(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma_desc*done=NULL;
	sun4i_callback callback={0};
	sun4i_dma*d;
	uintn_t flags;
	if(!state||!(d=state->controller))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	if(state->paused)goto out;
	state->paused=true;
	sun4i_ready_remove_locked(d,state);
	if(state->pchan!=UINT_MAX&&state->active){
		sun4i_dma_desc*desc=state->active;
		sun4i_dma_segment*segment=&desc->segments[desc->index];
		uint32_t count=sun4i_pchan_read(d,state->pchan,SUN4I_CHAN_COUNT);
		size_t remaining=MIN((size_t)count,segment->length);
		size_t complete=segment->length-remaining;
		state->resume_src=segment->src;
		state->resume_dst=segment->dst;
		if(((segment->cfg>>5)&3U)==SUN4I_MODE_LINEAR)
			state->resume_src+=complete;
		if(((segment->cfg>>21)&3U)==SUN4I_MODE_LINEAR)
			state->resume_dst+=complete;
		state->resume_length=remaining;
		state->resume_cfg=segment->cfg;
		state->resume_para=segment->para;
		state->resume_valid=remaining!=0;
		sun4i_release_pchan_locked(d,state->pchan);
		if(!remaining){
			bool period_end=segment->period_end;
			desc->index++;
			if(desc->cyclic){
				if(desc->index==desc->count)desc->index=0;
				if(period_end&&desc->tx.callback)
					callback=(sun4i_callback){desc->tx.callback,desc->tx.callback_param};
			}else if(desc->index==desc->count){
				state->active=NULL;
				done=desc;
				sun4i_record_locked(state,desc,DMA_TX_COMPLETE,0);
			}
		}
	}
	sun4i_schedule_locked(d);
out:
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(callback.callback)callback.callback(callback.parameter);
	if(done){
		if(done->tx.callback)done->tx.callback(done->tx.callback_param);
		free(done);
	}
	return 0;
}

static int sun4i_resume(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	uintn_t flags;
	if(!state)return EINVAL;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	if(state->paused){
		state->paused=false;
		sun4i_ready_add_locked(state->controller,state);
		sun4i_schedule_locked(state->controller);
	}
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return 0;
}

static int sun4i_terminate(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma_desc*discard=NULL;
	sun4i_dma_desc*tail=NULL;
	sun4i_dma_desc*desc;
	sun4i_dma*d;
	uintn_t flags;
	if(!state||!(d=state->controller))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	sun4i_ready_remove_locked(d,state);
	if((desc=state->active)!=NULL){
		size_t residue=sun4i_active_residue_locked(state);
		state->active=NULL;
		if(state->pchan!=UINT_MAX)sun4i_release_pchan_locked(d,state->pchan);
		sun4i_record_locked(state,desc,DMA_TX_ERROR,residue);
		sun4i_desc_append(&discard,&tail,desc);
	}
	while((desc=sun4i_desc_pop(&state->pending_head,&state->pending_tail))!=NULL){
		sun4i_record_locked(state,desc,DMA_TX_ERROR,desc->total);
		sun4i_desc_append(&discard,&tail,desc);
	}
	state->paused=false;
	state->resume_valid=false;
	sun4i_schedule_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	sun4i_free_list(discard,false);
	return 0;
}

static void sun4i_free_chan(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	uintn_t flags;
	if(!state)return;
	(void)sun4i_terminate(chan);
	flags=spinlock_lock_irqsave(&state->controller->lock);
	memzero(&state->config,sizeof(state->config));
	state->configured=false;
	state->translated=false;
	state->dedicated=false;
	state->endpoint=0;
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
}

static dma_status sun4i_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*txstate){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma_desc*desc;
	dma_status status=DMA_TX_UNKNOWN;
	uintn_t flags;
	if(!state||!cookie)return DMA_TX_UNKNOWN;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	desc=state->active;
	if(!desc||desc->tx.cookie!=cookie)
		for(desc=state->pending_head;desc;desc=desc->next)
			if(desc->tx.cookie==cookie)break;
	if(desc){
		size_t residue=desc==state->active?sun4i_active_residue_locked(state):desc->total;
		status=state->paused?DMA_TX_PAUSED:DMA_TX_IN_PROGRESS;
		if(txstate){
			txstate->residue=residue;
			txstate->transferred=desc->total-residue;
		}
	}else for(unsigned i=0;i<state->history_count;i++){
		unsigned at=(state->history_next+SUN4I_STATUS_HISTORY-1U-i)%SUN4I_STATUS_HISTORY;
		if(state->history[at].cookie!=cookie)continue;
		status=state->history[at].status;
		if(txstate){
			txstate->residue=state->history[at].residue;
			txstate->transferred=state->history[at].transferred;
		}
		break;
	}
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return status;
}

const dma_device_ops sun4i_dma_ops={
	.alloc_chan_resources=sun4i_alloc_chan,
	.free_chan_resources=sun4i_free_chan,
	.prep_memcpy=sun4i_prep_memcpy,
	.config=sun4i_config,
	.prep_slave_sg=sun4i_prep_slave_sg,
	.prep_dma_cyclic=sun4i_prep_cyclic,
	.tx_submit=sun4i_submit,
	.issue_pending=sun4i_issue_pending,
	.terminate_all=sun4i_terminate,
	.pause=sun4i_pause,
	.resume=sun4i_resume,
	.tx_status=sun4i_tx_status,
	.free_descriptor=sun4i_free_descriptor,
};
