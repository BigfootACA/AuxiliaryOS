/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pl330.h"

static int pl330_emit_normal(pl330_builder*b,pl330*d,unsigned event,pl330_desc*desc){
	size_t skip=desc->resume_offset;
	size_t total=0;
	int r;
	for(unsigned i=0;i<desc->segment_count;i++){
		pl330_segment segment=desc->segments[i];
		size_t segment_skip=0;
		if(skip>=segment.length){
			skip-=segment.length,total+=segment.length;
			continue;
		}
		if(skip){
			segment_skip=skip;
			if(desc->direction!=DMA_DEV_TO_MEM)segment.src+=skip;
			if(desc->direction!=DMA_MEM_TO_DEV)segment.dst+=skip;
			segment.length-=skip;
			skip=0;
		}
		desc->segments[i].program_offset=total+segment_skip;
		desc->segments[i].program_length=segment.length;
		desc->segments[i].program_address=desc->direction==DMA_MEM_TO_DEV?
			segment.src:segment.dst;
		desc->segments[i].code_start=b->offset;
		if((r=pl330_emit_linear_segment(b,d,desc,&segment))!=0)return r;
		desc->segments[i].code_end=b->offset;
		desc->segments[i].code_valid=true;
		total+=desc->segments[i].length;
	}
	if(skip||desc->resume_offset>=desc->length)return EALREADY;
	desc->completion_code=b->offset;
	if((r=pl330_emit_peripheral(b,PL330_CMD_SEV,PL330_COND_SINGLE,event))!=0)return r;
	return pl330_emit8(b,PL330_CMD_END);
}

static int pl330_emit_cyclic(pl330_builder*b,pl330*d,unsigned event,pl330_desc*desc){
	const pl330_segment*segment=&desc->segments[0];
	unsigned copies=1U+(desc->periods-1U)/256U;
	unsigned loops=desc->periods/copies;
	unsigned residue=desc->periods%copies;
	size_t forever_start,loop_start;
	int r;
	if(desc->segment_count!=1U||!desc->periods||!desc->period||desc->resume_offset)return EINVAL;
	desc->segments[0].program_offset=0;
	desc->segments[0].program_length=desc->length;
	desc->segments[0].program_address=desc->direction==DMA_MEM_TO_DEV?
		segment->src:segment->dst;
	desc->segments[0].code_start=b->offset;
	desc->segments[0].code_valid=true;
	desc->completion_code=SIZE_MAX;
	forever_start=b->offset;
	if((r=pl330_emit_mov(b,PL330_MOV_CCR,pl330_ccr(d,desc,desc->burst_len)))!=0)return r;
	if((r=pl330_emit_mov(b,PL330_MOV_SAR,(uint32_t)segment->src))!=0)return r;
	if((r=pl330_emit_mov(b,PL330_MOV_DAR,(uint32_t)segment->dst))!=0)return r;
	if((r=pl330_emit_lp(b,0,loops))!=0)return r;
	loop_start=b->offset;
	for(unsigned i=0;i<copies;i++){
		if((r=pl330_emit_period_data(b,d,desc))!=0)return r;
		if((r=pl330_emit_peripheral(b,PL330_CMD_SEV,PL330_COND_SINGLE,event))!=0)return r;
	}
	if((r=pl330_emit_lpend(b,0,b->offset-loop_start,false))!=0)return r;
	for(unsigned i=0;i<residue;i++){
		if((r=pl330_emit_period_data(b,d,desc))!=0)return r;
		if((r=pl330_emit_peripheral(b,PL330_CMD_SEV,PL330_COND_SINGLE,event))!=0)return r;
	}
	r=pl330_emit_lpend(b,1,b->offset-forever_start,true);
	desc->segments[0].code_end=b->offset;
	return r;
}

int pl330_build_mcode(pl330_channel*state,pl330_desc*desc,uint8_t*code){
	pl330*d=state?state->controller:NULL;
	pl330_builder builder={.code=code};
	unsigned slot;
	int r;
	if(unlikely(!d||!desc||!state->chan||state->event>=d->event_count))return EINVAL;
	if(unlikely(desc->width==0||desc->width>128U||(desc->width&(desc->width-1U))))return EINVAL;
	if(unlikely(!desc->burst_len||desc->burst_len>PL330_MAX_BURST))return EINVAL;
	slot=state->chan->id;
	if(slot>=d->channel_count)return EINVAL;
	for(unsigned i=0;i<desc->segment_count;i++){
		desc->segments[i].program_offset=0;
		desc->segments[i].program_length=0;
		desc->segments[i].program_address=0;
		desc->segments[i].code_start=0;
		desc->segments[i].code_end=0;
		desc->segments[i].code_valid=false;
	}
	if(code)memzero(code,PL330_MCODE_SIZE);
	if(desc->cyclic)r=pl330_emit_cyclic(&builder,d,state->event,desc);
	else r=pl330_emit_normal(&builder,d,state->event,desc);
	if(r)return r;
	if(code)dma_sync_single_for_device(d->dev,d->mcode_dma+slot*PL330_MCODE_SIZE,PL330_MCODE_SIZE,DMA_TO_DEVICE);
	return 0;
}

static int pl330_debug_execute(pl330*d,const uint8_t instruction[6],bool manager,unsigned channel){
	uint32_t inst0,inst1;
	unsigned spins=PL330_POLL_SPINS;
	while(pl330_read(d,PL330_DBGSTATUS)&BIT(0)){
		if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	inst0=((uint32_t)instruction[0]<<16)|((uint32_t)instruction[1]<<24);
	if(!manager)inst0|=BIT(0)|(channel<<8);
	inst1=(uint32_t)instruction[2]|((uint32_t)instruction[3]<<8)|
		((uint32_t)instruction[4]<<16)|((uint32_t)instruction[5]<<24);
	pl330_write(d,PL330_DBGINST0,inst0);
	pl330_write(d,PL330_DBGINST1,inst1);
	mem_barrier();
	pl330_write(d,PL330_DBGCMD,0);
	return 0;
}

int pl330_kill(pl330*d,bool manager,unsigned channel){
	uint8_t instruction[6]={PL330_CMD_KILL,0,0,0,0,0};
	unsigned reg=manager?PL330_DS:PL330_CS(channel);
	int r;
	if((pl330_read(d,reg)&PL330_STATE_MASK)==PL330_STATE_STOPPED)return 0;
	r=pl330_debug_execute(d,instruction,manager,channel);
	if(r)return r;
	for(unsigned spins=PL330_POLL_SPINS;spins;spins--){
		uint32_t state=pl330_read(d,reg);
		if((state&PL330_STATE_MASK)==PL330_STATE_STOPPED)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

int pl330_wait_stopped(pl330*d,unsigned channel){
	for(unsigned spins=PL330_POLL_SPINS;spins;spins--){
		if((pl330_read(d,PL330_CS(channel))&PL330_STATE_MASK)==PL330_STATE_STOPPED)return 0;
		cpu_relax();
	}
	return EBUSY;
}

int pl330_start(pl330_channel*state){
	pl330*d=state->controller;
	unsigned channel=state->hw_channel;
	unsigned slot=state->chan->id;
	uint32_t address=(uint32_t)(d->mcode_dma+slot*PL330_MCODE_SIZE);
	uint8_t instruction[6]={
		(uint8_t)(PL330_CMD_GO|(d->manager_ns?BIT(1):0)),
		(uint8_t)channel,(uint8_t)address,(uint8_t)(address>>8),
		(uint8_t)(address>>16),(uint8_t)(address>>24),
	};
	int r;
	pl330_write(d,PL330_INTCLR,BIT(state->event));
	pl330_write(d,PL330_INTEN,pl330_read(d,PL330_INTEN)|BIT(state->event));
	r=pl330_debug_execute(d,instruction,true,channel);
	if(r)pl330_write(d,PL330_INTEN,pl330_read(d,PL330_INTEN)&~BIT(state->event));
	return r;
}

void pl330_desc_append(pl330_desc**head,pl330_desc**tail,pl330_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

pl330_desc*pl330_desc_pop(pl330_desc**head,pl330_desc**tail){
	pl330_desc*desc=*head;
	if(!desc)return NULL;
	*head=desc->next;
	if(!*head)*tail=NULL;
	desc->next=NULL;
	return desc;
}

pl330_channel*pl330_get_channel(dma_chan*chan){
	pl330_channel*state=chan?chan->private:NULL;
	return state&&state->chan==chan?state:NULL;
}

void pl330_record_result(pl330_channel*state,const pl330_desc*desc,dma_status status,size_t transferred){
	if(!desc||!desc->tx.cookie)return;
	transferred=MIN(transferred,desc->length);
	state->history[state->history_next]=(pl330_result){
		.cookie=desc->tx.cookie,
		.status=status,
		.residue=desc->length-transferred,
		.transferred=transferred,
	};
	state->history_next=(state->history_next+1U)%PL330_STATUS_HISTORY;
	if(state->history_count<PL330_STATUS_HISTORY)state->history_count++;
}

void pl330_finish_list(pl330*d,pl330_desc*head){
	while(head){
		pl330_desc*next=head->next;
		if(head->error&&head->error!=ECANCELED)dev_error(
			d->dev,
			"PL330 channel %u request %u failed: %s",
			head->tx.chan?head->tx.chan->id:UINT_MAX,head->request,strerror(head->error)
		);
		free(head);
		head=next;
	}
}

void pl330_disable_event(pl330*d,unsigned id){
	pl330_write(d,PL330_INTEN,pl330_read(d,PL330_INTEN)&~BIT(id));
	pl330_write(d,PL330_INTCLR,BIT(id));
}

uint32_t pl330_count_mask(unsigned count){
	return count>=32U?UINT32_MAX:(BIT(count)-1U);
}

void pl330_wake_worker_locked(pl330*d){
	wait_queue_wake_all(&d->worker_wait);
}

void pl330_queue_done_locked(pl330*d,pl330_channel*state,pl330_desc*desc,bool callback){
	desc->invoke_callback=callback;
	desc->callback_epoch=state->callback_epoch;
	pl330_desc_append(&d->done_head,&d->done_tail,desc);
	pl330_wake_worker_locked(d);
}

void pl330_isolate_locked(pl330*d){
	pl330_write(d,PL330_INTEN,0);
	if(!d->irqs_masked){
		for(unsigned i=0;i<d->irq_count;i++)irq_disable(d->irqs[i]);
		d->irqs_masked=true;
	}
	d->failed=true;
}

void pl330_restore_irqs_locked(pl330*d){
	uint32_t inten=0;
	if(d->failed||!d->hardware_available)return;
	for(unsigned i=0;i<d->channel_count;i++){
		pl330_channel*state=&d->channel_state[i];
		if(state->running&&state->active&&!state->recovering)
			inten|=BIT(state->event);
	}
	pl330_write(d,PL330_INTEN,inten);
	if(d->irqs_masked){
		for(unsigned i=0;i<d->irq_count;i++)irq_enable(d->irqs[i]);
		d->irqs_masked=false;
	}
}

static size_t pl330_segment_progress(const pl330_segment*segment,uint32_t address){
	dma_addr_t delta;
	if(!segment->code_valid||address<segment->program_address)return SIZE_MAX;
	delta=(dma_addr_t)address-segment->program_address;
	if(delta>segment->program_length)return SIZE_MAX;
	return segment->program_offset+(size_t)delta;
}

size_t pl330_current_progress_locked(pl330_channel*state){
	pl330_desc*desc=state->active;
	pl330*d=state->controller;
	uint32_t address,pc;
	dma_addr_t code_base;
	size_t code_offset,match=SIZE_MAX;
	unsigned matches=0;
	if(!desc)return 0;
	if(!state->running)return desc->resume_offset;
	address=pl330_read(d,desc->direction==DMA_MEM_TO_DEV?PL330_SA(state->hw_channel):PL330_DA(state->hw_channel));
	if(!address)return desc->resume_offset;
	pc=pl330_read(d,PL330_CPC(state->hw_channel));
	code_base=d->mcode_dma+(size_t)state->chan->id*PL330_MCODE_SIZE;
	if((dma_addr_t)pc>=code_base&&(dma_addr_t)pc-code_base<PL330_MCODE_SIZE){
		code_offset=(size_t)((dma_addr_t)pc-code_base);
		if(!desc->cyclic&&code_offset>=desc->completion_code)return desc->length;
		for(unsigned i=0;i<desc->segment_count;i++){
			const pl330_segment*segment=&desc->segments[i];
			if(!segment->code_valid||code_offset<segment->code_start||code_offset>=segment->code_end)continue;
			match=pl330_segment_progress(segment,address);
			if(match==SIZE_MAX)match=segment->program_offset;
			return MIN(MAX(match,desc->resume_offset),desc->length);
		}
	}
	/* Some integrations do not expose CPC.  An address is useful only when
	 * exactly one programmed segment can own it; repeated/overlapping SG
	 * addresses otherwise have no conservative ordering interpretation. */
	for(unsigned i=0;i<desc->segment_count;i++){
		size_t progress=pl330_segment_progress(&desc->segments[i],address);
		if(progress==SIZE_MAX)continue;
		match=progress,matches++;
	}
	if(matches!=1U)return desc->resume_offset;
	return MIN(MAX(match,desc->resume_offset),desc->length);
}

bool pl330_worker_has_work_locked(pl330*d){
	if(d->worker_stopping||d->done_head)return true;
	if(!d->recovery_blocked&&(d->manager_recovery||d->recovery_channels))
		return true;
	for(unsigned i=0;i<d->channel_count;i++){
		pl330_channel*state=&d->channel_state[i];
		if(state->cyclic_callbacks)return true;
		if(!d->failed&&!state->paused&&!state->recovering&&((!state->active&&state->pending_head)||(state->active&&!state->running)))return true;
	}
	return false;
}

int pl330_reset_hardware(pl330*d,bool*ownership_safe){
	int r;
	*ownership_safe=false;
	if(!d->reset)return ENOTSUP;
	if((r=reset_control_assert(d->reset))!=0)return r;
	d->reset_deasserted=false;
	*ownership_safe=true;
	if((r=reset_control_deassert(d->reset))!=0)return r;
	d->reset_deasserted=true;
	pl330_write(d,PL330_INTEN,0);
	pl330_write(d,PL330_INTCLR,pl330_count_mask(d->event_count));
	if((pl330_read(d,PL330_DS)&PL330_STATE_MASK)!=PL330_STATE_STOPPED)return EIO;
	if((pl330_read(d,PL330_FSM)&BIT(0))||(pl330_read(d,PL330_FSC)&pl330_count_mask(d->hw_channel_count)))
		return EIO;
	for(unsigned i=0;i<d->hw_channel_count;i++)
		if((pl330_read(d,PL330_CS(i))&PL330_STATE_MASK)!=PL330_STATE_STOPPED)return EIO;
	return 0;
}

void pl330_recover(pl330*d){
	uint32_t target,safe=0;
	uintn_t flags;
	bool manager,manager_stopped=true,reset_safe=false;
	int first_error=0,reset_error=0;
	(void)mutex_lock_uninterruptible(&d->control_lock);
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->worker_stopping||d->recovery_blocked||(!d->manager_recovery&&!d->recovery_channels)){
		spinlock_unlock_irqrestore(&d->lock,flags);
		mutex_unlock(&d->control_lock);
		return;
	}
	manager=d->manager_recovery;
	target=d->recovery_channels;
	if(manager)target=pl330_count_mask(d->hw_channel_count);
	spinlock_unlock_irqrestore(&d->lock,flags);

	if(manager&&(first_error=pl330_kill(d,true,0))!=0)
		manager_stopped=false;
	if(manager_stopped)for(unsigned i=0;i<d->hw_channel_count;i++){
		int r;
		if(!(target&BIT(i)))continue;
		r=pl330_kill(d,false,i);
		if(!r)safe|=BIT(i);
		else if(!first_error)first_error=r;
	}
	if(!manager_stopped)safe=0;
	if(first_error){
		reset_error=pl330_reset_hardware(d,&reset_safe);
		if(reset_safe)safe=pl330_count_mask(d->hw_channel_count);
	}

	flags=spinlock_lock_irqsave(&d->lock);
	if(reset_safe){
		d->manager_recovery=false;
		d->recovery_channels=0;
	}else{
		d->recovery_channels&=~safe;
		if(manager&&manager_stopped)d->manager_recovery=false;
	}
	for(unsigned i=0;i<d->channel_count;i++){
		pl330_channel*state=&d->channel_state[i];
		pl330_desc*desc;
		if(!(safe&BIT(state->hw_channel)))continue;
		state->running=false;
		state->paused=false;
		state->recovering=false;
		if((desc=state->active)!=NULL){
			state->active=NULL;
			if(!desc->error)desc->error=EIO;
			pl330_record_result(state,desc,DMA_TX_ERROR,state->recovery_progress);
			pl330_queue_done_locked(d,state,desc,desc->error!=ECANCELED);
		}
	}
	if(reset_safe)for(unsigned i=0;i<d->channel_count;i++)
		d->channel_state[i].recovering=false;
	if(reset_safe&&reset_error)d->hardware_available=false;
	else if(!first_error||!reset_error)d->hardware_available=true;
	if((d->manager_recovery||d->recovery_channels)&&first_error)
		d->recovery_blocked=true;
	d->failed=!d->hardware_available||d->manager_recovery||
		d->recovery_channels;
	if(!d->failed){
		d->recovery_blocked=false;
		pl330_restore_irqs_locked(d);
	}
	pl330_wake_worker_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(first_error&&!reset_safe)dev_error(d->dev,"PL330 recovery stopped with live hardware ownership: %s",strerror(first_error));
	else if(reset_safe&&reset_error)dev_error(d->dev,"PL330 reset stopped DMA but controller restart failed: %s",strerror(reset_error));
	mutex_unlock(&d->control_lock);
}

void pl330_start_channel(pl330_channel*state){
	pl330*d=state->controller;
	pl330_desc*desc;
	uintn_t flags;
	int r;
	(void)mutex_lock_uninterruptible(&d->control_lock);
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->worker_stopping||d->failed||state->paused||state->recovering||state->running||(!state->active&&!state->pending_head))goto unlock;
	spinlock_unlock_irqrestore(&d->lock,flags);
	if((r=pl330_wait_stopped(d,state->hw_channel))!=0){
		flags=spinlock_lock_irqsave(&d->lock);
		state->recovering=true;
		d->recovery_channels|=BIT(state->hw_channel);
		d->recovery_blocked=false;
		pl330_isolate_locked(d);
		pl330_wake_worker_locked(d);
		spinlock_unlock_irqrestore(&d->lock,flags);
		mutex_unlock(&d->control_lock);
		return;
	}
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->worker_stopping||d->failed||state->paused||state->recovering||state->running||(!state->active&&!state->pending_head))goto unlock;
	if(!state->active){
		state->active=pl330_desc_pop(&state->pending_head,&state->pending_tail);
	}
	desc=state->active;
	spinlock_unlock_irqrestore(&d->lock,flags);
	r=pl330_build_mcode(state,desc,d->mcode+(size_t)state->chan->id*PL330_MCODE_SIZE);
	if(!r){
		mem_barrier();
		r=pl330_start(state);
	}
	flags=spinlock_lock_irqsave(&d->lock);
	if(!r&&state->active==desc){
		state->running=true;
		if(state->recovering||d->manager_recovery||(d->recovery_channels&BIT(state->hw_channel)))
			pl330_isolate_locked(d);
	}else if(state->active==desc){
		state->active=NULL;
		state->running=false;
		desc->error=r;
		pl330_record_result(state,desc,DMA_TX_ERROR,desc->resume_offset);
		pl330_queue_done_locked(d,state,desc,true);
		if(r==ETIMEDOUT){
			d->manager_recovery=true;
			d->recovery_blocked=false;
			pl330_isolate_locked(d);
		}
	}
	pl330_wake_worker_locked(d);
	unlock:
	spinlock_unlock_irqrestore(&d->lock,flags);
	mutex_unlock(&d->control_lock);
}
