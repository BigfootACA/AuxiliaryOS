/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pl330.h"

void pl330_issue_pending(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	uintn_t flags;
	if(!state)return;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	pl330_wake_worker_locked(state->controller);
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
}

int pl330_pause(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	pl330_desc*desc;
	size_t progress;
	uintn_t flags;
	int r=0;
	if(!state||(d=state->controller)==NULL)return EINVAL;
	(void)mutex_lock_uninterruptible(&d->control_lock);
	flags=spinlock_lock_irqsave(&d->lock);
	if(state->paused)goto out;
	desc=state->active;
	if(desc&&desc->cyclic){
		r=ENOTSUP;
		goto out;
	}
	state->paused=true;
	if(!desc||!state->running)goto out;
	pl330_disable_event(d,state->event);
	progress=pl330_current_progress_locked(state);
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(desc->direction!=DMA_MEM_TO_MEM){
		unsigned spins;
		for(spins=PL330_POLL_SPINS;spins;spins--){
			uint32_t hw=pl330_read(d,PL330_CS(state->hw_channel))&PL330_STATE_MASK;
			if(hw==PL330_STATE_STOPPED||hw==PL330_STATE_WFP||hw==PL330_STATE_FAULTING)break;
			cpu_relax();
		}
		if(!spins)r=EBUSY;
		flags=spinlock_lock_irqsave(&d->lock);
		progress=pl330_current_progress_locked(state);
		spinlock_unlock_irqrestore(&d->lock,flags);
	}
	if(!r)r=pl330_kill(d,false,state->hw_channel);
	flags=spinlock_lock_irqsave(&d->lock);
	if(r){
		state->paused=false;
		state->recovering=true;
		state->recovery_progress=progress;
		if(state->active&&!state->active->error)state->active->error=EIO;
		d->recovery_channels|=BIT(state->hw_channel);
		d->recovery_blocked=false;
		pl330_isolate_locked(d);
		pl330_wake_worker_locked(d);
		goto out;
	}
	progress=MIN(progress,desc->length);
	progress-=progress%desc->width;
	desc->resume_offset=progress;
	state->running=false;
	out:
	spinlock_unlock_irqrestore(&d->lock,flags);
	mutex_unlock(&d->control_lock);
	return r;
}

int pl330_resume(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	uintn_t flags;
	int r=0;
	if(!state||(d=state->controller)==NULL)return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	if(!state->paused)goto out;
	if(d->failed){
		r=EIO;
		goto out;
	}
	state->paused=false;
	if(state->active&&!state->running){
		pl330_desc*desc=state->active;
		if(desc->resume_offset>=desc->length){
			state->active=NULL;
			pl330_record_result(state,desc,DMA_TX_COMPLETE,desc->length);
			pl330_queue_done_locked(d,state,desc,true);
		}
	}
	pl330_wake_worker_locked(d);
	out:
	spinlock_unlock_irqrestore(&d->lock,flags);
	return r;
}

dma_status pl330_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*txstate){
	pl330_channel*state=pl330_get_channel(chan);
	pl330_desc*desc;
	dma_status status=DMA_TX_UNKNOWN;
	uintn_t flags;
	if(!state||!cookie)return DMA_TX_UNKNOWN;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	desc=state->active;
	if(!desc||desc->tx.cookie!=cookie)
		for(desc=state->pending_head;desc;desc=desc->next)
			if(desc->tx.cookie==cookie)break;
	if(desc){
		size_t progress=desc==state->active?pl330_current_progress_locked(state):0;
		status=desc->error?DMA_TX_ERROR:(state->paused?DMA_TX_PAUSED:DMA_TX_IN_PROGRESS);
		if(txstate){
			txstate->transferred=progress;
			txstate->residue=desc->cyclic&&progress==desc->length?0:desc->length-progress;
		}
	}else{
		for(unsigned i=0;i<state->history_count;i++){
			unsigned at=(state->history_next+PL330_STATUS_HISTORY-1U-i)%PL330_STATUS_HISTORY;
			if(state->history[at].cookie==cookie){
				status=state->history[at].status;
				if(txstate){
					txstate->residue=state->history[at].residue;
					txstate->transferred=state->history[at].transferred;
				}
				break;
			}
		}
	}
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return status;
}

int pl330_terminate(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	pl330_desc*discard=NULL;
	pl330_desc*tail=NULL;
	pl330_desc*desc;
	uintn_t flags;
	bool must_stop=false;
	int r=0;
	if(!state||(d=state->controller)==NULL)return EINVAL;
	(void)mutex_lock_uninterruptible(&d->control_lock);
	flags=spinlock_lock_irqsave(&d->lock);
	state->callback_epoch++;
	if(!state->callback_epoch)state->callback_epoch++;
	state->cyclic_callbacks=0;
	pl330_disable_event(d,state->event);
	desc=state->active;
	if(desc){
		if(state->running)desc->resume_offset=pl330_current_progress_locked(state);
		desc->error=ECANCELED;
		state->recovery_progress=desc->resume_offset;
		must_stop=state->running||state->recovering;
		state->paused=true;
	}
	while((desc=pl330_desc_pop(&state->pending_head,&state->pending_tail))!=NULL){
		desc->error=ECANCELED;
		pl330_record_result(state,desc,DMA_TX_ERROR,0);
		pl330_desc_append(&discard,&tail,desc);
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(must_stop)r=pl330_kill(d,false,state->hw_channel);
	flags=spinlock_lock_irqsave(&d->lock);
	desc=state->active;
	if(!r&&desc){
		state->active=NULL;
		state->running=false;
		state->paused=false;
		state->recovering=false;
		d->recovery_channels&=~BIT(state->hw_channel);
		pl330_record_result(state,desc,DMA_TX_ERROR,desc->resume_offset);
		pl330_desc_append(&discard,&tail,desc);
	}else if(r&&desc){
		state->paused=false;
		state->recovering=true;
		d->recovery_channels|=BIT(state->hw_channel);
		d->recovery_blocked=false;
		pl330_isolate_locked(d);
		pl330_wake_worker_locked(d);
	}else state->paused=false;
	if(!d->manager_recovery&&!d->recovery_channels&&d->hardware_available){
		d->failed=false;
		d->recovery_blocked=false;
		pl330_restore_irqs_locked(d);
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	mutex_unlock(&d->control_lock);
	pl330_finish_list(d,discard);
	pl330_synchronize_callbacks(state);
	return r;
}
