/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A31 and later DMA channel scheduling and state tracking. */

#include "sun6i-dma.h"

void sun6i_ready_add_locked(sun6i_dma*d,sun6i_dma_chan*state){
	if(state->ready||state->paused||state->active||!state->pending_head||d->removing)return;
	state->ready=true;
	state->ready_next=NULL;
	if(d->ready_tail)d->ready_tail->ready_next=state;
	else d->ready_head=state;
	d->ready_tail=state;
}

static void sun6i_ready_remove_locked(sun6i_dma*d,sun6i_dma_chan*state){
	sun6i_dma_chan**at;
	if(!state->ready)return;
	for(at=&d->ready_head;*at&&*at!=state;at=&(*at)->ready_next);
	if(*at){
		*at=state->ready_next;
		if(d->ready_tail==state){
			d->ready_tail=NULL;
			for(sun6i_dma_chan*it=d->ready_head;it;it=it->ready_next)
				d->ready_tail=it;
		}
	}
	state->ready=false;
	state->ready_next=NULL;
}

static sun6i_dma_chan*sun6i_ready_pop_locked(sun6i_dma*d){
	sun6i_dma_chan*state=d->ready_head;
	if(state){
		d->ready_head=state->ready_next;
		if(!d->ready_head)d->ready_tail=NULL;
		state->ready=false;
		state->ready_next=NULL;
	}
	return state;
}

static void sun6i_set_irq_locked(sun6i_dma*d,unsigned pchan,uint32_t event){
	unsigned group=pchan/SUN6I_IRQ_CHANNELS;
	unsigned shift=(pchan%SUN6I_IRQ_CHANNELS)*SUN6I_IRQ_WIDTH;
	uint32_t value=sun6i_read(d,SUN6I_IRQ_ENABLE(group));
	value&=~(UINT32_C(7)<<shift),value|=(event&7U)<<shift;
	sun6i_write(d,SUN6I_IRQ_ENABLE(group),value);
}

static void sun6i_clear_irq_locked(sun6i_dma*d,unsigned pchan){
	unsigned group=pchan/SUN6I_IRQ_CHANNELS;
	unsigned shift=(pchan%SUN6I_IRQ_CHANNELS)*SUN6I_IRQ_WIDTH;
	sun6i_write(d,SUN6I_IRQ_STATUS(group),UINT32_C(7)<<shift);
}

static bool sun6i_start_locked(sun6i_dma*d,unsigned id,sun6i_dma_chan*state){
	sun6i_dma_desc*desc=sun6i_desc_pop(&state->pending_head,&state->pending_tail);
	if(!desc)return false;
	state->active=desc;
	state->pchan=id;
	d->pchans[id].owner=state;
	sun6i_chan_write(d,id,SUN6I_CHAN_ENABLE,0);
	sun6i_chan_write(d,id,SUN6I_CHAN_PAUSE,0);
	sun6i_clear_irq_locked(d,id);
	sun6i_set_irq_locked(d,id,desc->cyclic?SUN6I_IRQ_PACKAGE:SUN6I_IRQ_QUEUE);
	mem_barrier();
	sun6i_chan_write(d,id,SUN6I_CHAN_LLI,(uint32_t)desc->lli_dma);
	sun6i_chan_write(d,id,SUN6I_CHAN_ENABLE,SUN6I_CHAN_START);
	return true;
}

void sun6i_release_pchan_locked(sun6i_dma*d,unsigned id){
	sun6i_dma_chan*state=d->pchans[id].owner;
	sun6i_chan_write(d,id,SUN6I_CHAN_ENABLE,0);
	sun6i_chan_write(d,id,SUN6I_CHAN_PAUSE,0);
	sun6i_set_irq_locked(d,id,0);
	sun6i_clear_irq_locked(d,id);
	d->pchans[id].owner=NULL;
	if(state)state->pchan=UINT_MAX;
}

void sun6i_schedule_locked(sun6i_dma*d){
	if(d->removing)return;
	for(unsigned id=0;id<d->pchan_count&&d->ready_head;id++){
		sun6i_dma_chan*state;
		if(d->pchans[id].owner)continue;
		state=sun6i_ready_pop_locked(d);
		if(!sun6i_start_locked(d,id,state)&&state->pending_head)
			sun6i_ready_add_locked(d,state);
	}
}

void sun6i_record_locked(sun6i_dma_chan*state,sun6i_dma_desc*desc,dma_status status,size_t residue){
	sun6i_dma_history*entry=&state->history[state->history_next];
	entry->cookie=desc->tx.cookie;
	entry->status=status;
	entry->residue=MIN(residue,desc->total);
	entry->transferred=desc->total-entry->residue;
	state->history_next=(state->history_next+1U)%SUN6I_STATUS_HISTORY;
	if(state->history_count<SUN6I_STATUS_HISTORY)state->history_count++;
}

static size_t sun6i_active_residue_locked(sun6i_dma_chan*state){
	sun6i_dma_desc*desc=state->active;
	sun6i_dma*d=state->controller;
	uint32_t next,count;
	unsigned current=UINT_MAX;
	size_t residue;
	if(!desc||state->pchan==UINT_MAX)return desc?desc->total:0;
	next=sun6i_chan_read(d,state->pchan,SUN6I_CHAN_LLI);
	count=sun6i_chan_read(d,state->pchan,SUN6I_CHAN_CURRENT_COUNT);
	for(unsigned i=0;i<desc->lli_count;i++)if(desc->lli[i].next==next){
		current=i;
		break;
	}
	if(current==UINT_MAX)return MIN((size_t)count,desc->total);
	residue=MIN((size_t)count,(size_t)desc->lli[current].len);
	for(unsigned i=current+1U;i<desc->lli_count;i++){
		if(desc->lli[i].len>SIZE_MAX-residue)return desc->total;
		residue+=desc->lli[i].len;
	}
	return MIN(residue,desc->total);
}

static dma_cookie_t sun6i_submit(dma_async_tx_descriptor*tx){
	sun6i_dma_chan*state=tx&&tx->chan?sun6i_channel(tx->chan):NULL;
	sun6i_dma_desc*desc=(sun6i_dma_desc*)tx;
	sun6i_dma*d;
	dma_cookie_t cookie;
	uintn_t flags;
	if(!state||!(d=state->controller)||tx->cookie||desc->next)
		return DMA_COOKIE_INVALID;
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
	sun6i_desc_append(&state->pending_head,&state->pending_tail,desc);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return cookie;
}

static void sun6i_issue_pending(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	uintn_t flags;
	if(!state)return;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	sun6i_ready_add_locked(state->controller,state);
	sun6i_schedule_locked(state->controller);
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
}

static int sun6i_pause(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	uintn_t flags;
	if(!state)return EINVAL;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	if(!state->paused){
		state->paused=true;
		sun6i_ready_remove_locked(state->controller,state);
		if(state->pchan!=UINT_MAX)sun6i_chan_write(state->controller,state->pchan,SUN6I_CHAN_PAUSE,SUN6I_CHAN_PAUSED);
	}
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return 0;
}

static int sun6i_resume(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	uintn_t flags;
	if(!state)return EINVAL;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	if(state->paused){
		state->paused=false;
		if(state->pchan!=UINT_MAX)sun6i_chan_write(state->controller,state->pchan,SUN6I_CHAN_PAUSE,0);
		else sun6i_ready_add_locked(state->controller,state);
		sun6i_schedule_locked(state->controller);
	}
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return 0;
}

static int sun6i_terminate(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma_desc*discard=NULL;
	sun6i_dma_desc*tail=NULL;
	sun6i_dma_desc*desc;
	sun6i_dma*d;
	uintn_t flags;
	if(!state||!(d=state->controller))return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	sun6i_ready_remove_locked(d,state);
	if((desc=state->active)!=NULL){
		size_t residue=sun6i_active_residue_locked(state);
		state->active=NULL;
		if(state->pchan!=UINT_MAX)sun6i_release_pchan_locked(d,state->pchan);
		sun6i_record_locked(state,desc,DMA_TX_ERROR,residue);
		sun6i_desc_append(&discard,&tail,desc);
	}
	while((desc=sun6i_desc_pop(&state->pending_head,&state->pending_tail))!=NULL){
		sun6i_record_locked(state,desc,DMA_TX_ERROR,desc->total);
		sun6i_desc_append(&discard,&tail,desc);
	}
	state->paused=false;
	sun6i_schedule_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	sun6i_retire_list(d,discard,false);
	return 0;
}

static void sun6i_free_chan(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	uintn_t flags;
	if(!state)return;
	(void)sun6i_terminate(chan);
	flags=spinlock_lock_irqsave(&state->controller->lock);
	memzero(&state->config,sizeof(state->config));
	state->configured=false;
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
}

static dma_status sun6i_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*txstate){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma_desc*desc;
	dma_status status=DMA_TX_UNKNOWN;
	uintn_t flags;
	if(!state||!cookie)return DMA_TX_UNKNOWN;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	desc=state->active;
	if(!desc||desc->tx.cookie!=cookie)
		for(desc=state->pending_head;desc;desc=desc->next)
			if(desc->tx.cookie==cookie)break;
	if(desc){
		size_t residue=desc==state->active?sun6i_active_residue_locked(state):desc->total;
		status=state->paused?DMA_TX_PAUSED:DMA_TX_IN_PROGRESS;
		if(txstate){
			txstate->residue=residue;
			txstate->transferred=desc->total-residue;
		}
	}else for(unsigned i=0;i<state->history_count;i++){
		unsigned at=(state->history_next+SUN6I_STATUS_HISTORY-1U-i)%
			SUN6I_STATUS_HISTORY;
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

const dma_device_ops sun6i_dma_ops={
	.alloc_chan_resources=sun6i_alloc_chan,
	.free_chan_resources=sun6i_free_chan,
	.prep_memcpy=sun6i_prep_memcpy,
	.config=sun6i_config,
	.prep_slave_sg=sun6i_prep_slave_sg,
	.prep_dma_cyclic=sun6i_prep_cyclic,
	.tx_submit=sun6i_submit,
	.issue_pending=sun6i_issue_pending,
	.terminate_all=sun6i_terminate,
	.pause=sun6i_pause,
	.resume=sun6i_resume,
	.tx_status=sun6i_tx_status,
	.free_descriptor=sun6i_free_descriptor,
};
