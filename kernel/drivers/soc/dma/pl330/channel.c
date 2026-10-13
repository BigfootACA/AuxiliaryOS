/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pl330.h"

static void pl330_process_done(pl330*d,pl330_desc*desc){
	pl330_channel*state=pl330_get_channel(desc->tx.chan);
	dma_async_callback callback=NULL;
	void*parameter=NULL;
	uintn_t flags;
	bool inflight=false;
	flags=spinlock_lock_irqsave(&d->lock);
	if(state&&!d->worker_stopping&&desc->invoke_callback&&desc->callback_epoch==state->callback_epoch&&desc->tx.callback){
		state->callback_inflight++;
		callback=desc->tx.callback;
		parameter=desc->tx.callback_param;
		inflight=true;
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(desc->error&&desc->error!=ECANCELED)dev_error(
		d->dev,
		"PL330 channel %u request %u failed: %s",
		desc->tx.chan?desc->tx.chan->id:UINT_MAX,desc->request,strerror(desc->error)
	);
	if(callback)callback(parameter);
	if(inflight){
		flags=spinlock_lock_irqsave(&d->lock);
		if(state->callback_inflight)state->callback_inflight--;
		wait_queue_wake_all(&state->callback_wait);
		spinlock_unlock_irqrestore(&d->lock,flags);
	}
	free(desc);
}

static bool pl330_process_cyclic(pl330*d){
	dma_async_callback callback=NULL;
	pl330_channel*selected=NULL;
	void*parameter=NULL;
	uintn_t flags=spinlock_lock_irqsave(&d->lock);
	for(unsigned i=0;i<d->channel_count;i++){
		pl330_channel*state=&d->channel_state[i];
		if(!state->cyclic_callbacks)continue;
		state->cyclic_callbacks--;
		if(!d->worker_stopping&&state->active&&state->active->cyclic&&state->active->tx.callback){
			selected=state,state->callback_inflight++;
			callback=state->active->tx.callback;
			parameter=state->active->tx.callback_param;
		}
		break;
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(!selected&&!callback)return false;
	if(callback)callback(parameter);
	if(selected){
		flags=spinlock_lock_irqsave(&d->lock);
		if(selected->callback_inflight)selected->callback_inflight--;
		wait_queue_wake_all(&selected->callback_wait);
		spinlock_unlock_irqrestore(&d->lock,flags);
	}
	return true;
}

int pl330_worker(void*argument){
	pl330*d=argument;
	for(;;){
		pl330_desc*done=NULL;
		pl330_channel*start=NULL;
		bool recover=false,cyclic=false,stop=false;
		uintn_t flags=spinlock_lock_irqsave(&d->lock);
		while(!pl330_worker_has_work_locked(d)){
			int r=wait_queue_wait_guarded_irqsave(
				&d->worker_wait,&d->lock,&flags);
			if(r){
				spinlock_unlock_irqrestore(&d->lock,flags);
				return r;
			}
		}
		if(d->worker_stopping){
			for(unsigned i=0;i<d->channel_count;i++)
				d->channel_state[i].cyclic_callbacks=0;
			done=pl330_desc_pop(&d->done_head,&d->done_tail);
			if(done)done->invoke_callback=false;
			else stop=true;
		}else if(!d->recovery_blocked&&(d->manager_recovery||d->recovery_channels))recover=true;
		else if(d->done_head)
			done=pl330_desc_pop(&d->done_head,&d->done_tail);
		else{
			for(unsigned i=0;i<d->channel_count;i++)if(d->channel_state[i].cyclic_callbacks){
				cyclic=true;
				break;
			}
			if(!cyclic)for(unsigned i=0;i<d->channel_count;i++){
				pl330_channel*state=&d->channel_state[i];
				if(!d->failed&&!state->paused&&!state->recovering&&!state->running&&(state->active||state->pending_head)){
					start=state;
					break;
				}
			}
		}
		spinlock_unlock_irqrestore(&d->lock,flags);
		if(stop)break;
		if(recover)pl330_recover(d);
		else if(done)pl330_process_done(d,done);
		else if(cyclic)(void)pl330_process_cyclic(d);
		else if(start)pl330_start_channel(start);
	}
	return 0;
}

bool pl330_irq(unsigned irq,void*arg){
	pl330*d=arg;
	uint32_t events,faults,manager_fault;
	uintn_t flags;
	bool handled=false;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->lock);
	events=pl330_read(d,PL330_ES)&pl330_read(d,PL330_INTEN)&
		pl330_count_mask(d->event_count);
	faults=pl330_read(d,PL330_FSC)&pl330_count_mask(d->hw_channel_count);
	manager_fault=pl330_read(d,PL330_FSM)&BIT(0);
	if(events)pl330_write(d,PL330_INTCLR,events);
	if(manager_fault||faults){
		uint32_t affected=manager_fault?
			pl330_count_mask(d->hw_channel_count):faults;
		handled=true;
		for(unsigned i=0;i<d->channel_count;i++){
			pl330_channel*state=&d->channel_state[i];
			if(!(affected&BIT(state->hw_channel)))continue;
			state->recovery_progress=state->active?
				pl330_current_progress_locked(state):0;
			state->recovering=true;
			if(state->active&&!state->active->error)
				state->active->error=EIO;
		}
		if(manager_fault)d->manager_recovery=true;
		d->recovery_channels|=affected;
		d->recovery_blocked=false;
		pl330_isolate_locked(d);
	}
	for(unsigned event=0;events;event++,events>>=1){
		pl330_channel*state;
		pl330_desc*desc;
		unsigned owner;
		if(!(events&1U))continue;
		handled=true;
		owner=d->event_owner[event];
		if(!owner||owner>d->channel_count)continue;
		state=&d->channel_state[owner-1U];
		if(state->recovering)continue;
		desc=state->active;
		if(desc&&desc->cyclic){
			if(desc->tx.callback&&state->cyclic_callbacks!=UINT_MAX)
				state->cyclic_callbacks++;
			continue;
		}
		pl330_disable_event(d,state->event);
		state->running=false;
		if(desc){
			state->active=NULL;
			desc->error=0;
			pl330_record_result(state,desc,DMA_TX_COMPLETE,desc->length);
			pl330_queue_done_locked(d,state,desc,true);
		}
	}
	if(handled)pl330_wake_worker_locked(d);
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(manager_fault)dev_error(d->dev,"PL330 manager fault; recovery queued");
	return handled;
}

int pl330_alloc_chan(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	uintn_t flags;
	if(!state||(d=state->controller)==NULL||chan->id>=d->channel_count)
		return EINVAL;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->failed||state->active||state->pending_head||state->callback_inflight){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return d->failed?EIO:EBUSY;
	}
	if(chan->request!=UINT32_MAX&&(chan->request>=d->peripheral_count||
		(d->manager_ns&&!(d->peripheral_ns&BIT(chan->request))))){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return EINVAL;
	}
	state->configured=false;
	state->running=false;
	state->paused=false;
	state->recovering=false;
	state->cyclic_callbacks=0;
	state->callback_epoch++;
	if(!state->callback_epoch)state->callback_epoch++;
	state->history_next=state->history_count=0;
	memzero(&state->config,sizeof(state->config));
	memzero(state->history,sizeof(state->history));
	spinlock_unlock_irqrestore(&d->lock,flags);
	return 0;
}

void pl330_synchronize_callbacks(pl330_channel*state){
	pl330*d=state->controller;
	bool may_sleep=task_current()!=NULL&&task_current()!=d->worker&&
		sched_is_enabled()&&irq_enabled();
	uintn_t flags;
	if(task_current()==d->worker)return;
	flags=spinlock_lock_irqsave(&d->lock);
	while(state->callback_inflight){
		if(may_sleep){
			int r=wait_queue_wait_guarded_irqsave(
				&state->callback_wait,&d->lock,&flags);
			if(!r||r==EINTR)continue;
		}
		spinlock_unlock_irqrestore(&d->lock,flags);
		cpu_relax();
		flags=spinlock_lock_irqsave(&d->lock);
	}
	spinlock_unlock_irqrestore(&d->lock,flags);
}

void pl330_free_chan(dma_chan*chan){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	uintn_t flags;
	int r;
	if(!state)return;
	d=state->controller;
	r=pl330_terminate(chan);
	if(r)dev_error(d->dev,"PL330 channel %u release retained active DMA: %s",chan->id,strerror(r));
	flags=spinlock_lock_irqsave(&d->lock);
	state->configured=false;
	memzero(&state->config,sizeof(state->config));
	spinlock_unlock_irqrestore(&d->lock,flags);
}

static bool pl330_valid_buswidth(dma_slave_buswidth width){
	return width==DMA_SLAVE_BUSWIDTH_UNDEFINED||
		width==DMA_SLAVE_BUSWIDTH_1_BYTE||
		width==DMA_SLAVE_BUSWIDTH_2_BYTES||
		width==DMA_SLAVE_BUSWIDTH_4_BYTES||
		width==DMA_SLAVE_BUSWIDTH_8_BYTES;
}

int pl330_config(dma_chan*chan,const dma_slave_config*config){
	pl330_channel*state=pl330_get_channel(chan);
	uintn_t flags;
	if(!state||!config)return EINVAL;
	if(config->direction==DMA_MEM_TO_MEM||config->direction==DMA_DEV_TO_DEV)
		return ENOTSUP;
	if(config->direction!=DMA_TRANS_NONE&&config->direction!=DMA_MEM_TO_DEV&&config->direction!=DMA_DEV_TO_MEM)return EINVAL;
	if(!pl330_valid_buswidth(config->src_addr_width)||!pl330_valid_buswidth(config->dst_addr_width))return EINVAL;
	if(config->src_maxburst>PL330_MAX_BURST||config->dst_maxburst>PL330_MAX_BURST)return EINVAL;
	if(config->src_addr>UINT32_MAX||config->dst_addr>UINT32_MAX||(!!config->peripheral_config!=!!config->peripheral_size))return EINVAL;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	state->config=*config;
	state->configured=true;
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return 0;
}

static pl330_desc*pl330_alloc_desc(dma_chan*chan,unsigned segments){
	pl330_desc*desc;
	size_t allocation;
	if(!segments||segments>(SIZE_MAX-sizeof(*desc))/sizeof(desc->segments[0]))
		return NULL;
	allocation=sizeof(*desc)+(size_t)segments*sizeof(desc->segments[0]);
	if(!(desc=zalloc(allocation)))return NULL;
	desc->tx.chan=chan;
	desc->segment_count=segments;
	return desc;
}

dma_async_tx_descriptor*pl330_prep_memcpy(
	dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t len,unsigned flags
){
	pl330_channel*state=pl330_get_channel(chan);
	pl330*d;
	pl330_desc*desc;
	unsigned width,burst;
	if(!state||!len||src>UINT32_MAX||dst>UINT32_MAX)return NULL;
	d=state->controller;
	if(!d||len-1U>UINT32_MAX-src||len-1U>UINT32_MAX-dst)return NULL;
	width=d->bus_width;
	while(width>1U&&((src|dst|len)&(width-1U)))width>>=1;
	burst=d->bus_width*d->buffer_depth/d->hw_channel_count/width;
	burst=MAX(1U,MIN(burst,PL330_MAX_BURST));
	if(width<d->bus_width)burst=1U;
	if(!(desc=pl330_alloc_desc(chan,1)))return NULL;
	desc->direction=DMA_MEM_TO_MEM;
	desc->width=width;
	desc->burst_len=burst;
	desc->flags=flags;
	desc->length=len;
	desc->segments[0]=(pl330_segment){.src=src,.dst=dst,.length=len};
	if(pl330_build_mcode(state,desc,NULL)!=0){
		free(desc);
		return NULL;
	}
	return &desc->tx;
}

static int pl330_slave_parameters(pl330_channel*state,dma_transfer_direction direction,dma_addr_t*peripheral,unsigned*width,unsigned*burst,unsigned*request){
	dma_slave_config config;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	if(!state->configured){
		spinlock_unlock_irqrestore(&state->controller->lock,flags);
		return EINVAL;
	}
	config=state->config;
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	if(config.direction!=DMA_TRANS_NONE&&config.direction!=direction)
		return EINVAL;
	if(direction==DMA_MEM_TO_DEV){
		*peripheral=config.dst_addr;
		*width=config.dst_addr_width?:1U;
		*burst=config.dst_maxburst?:1U;
	}else if(direction==DMA_DEV_TO_MEM){
		*peripheral=config.src_addr;
		*width=config.src_addr_width?:1U;
		*burst=config.src_maxburst?:1U;
	}else return ENOTSUP;
	*request=state->chan->request==UINT32_MAX?
		config.slave_id:state->chan->request;
	if(*request>=state->controller->peripheral_count||*peripheral>UINT32_MAX||(*peripheral&(*width-1U)))return EINVAL;
	if(state->controller->manager_ns&&!(state->controller->peripheral_ns&BIT(*request)))return EINVAL;
	return 0;
}

dma_async_tx_descriptor*pl330_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_len,dma_transfer_direction direction,unsigned flags){
	pl330_channel*state=pl330_get_channel(chan);
	pl330_desc*desc;
	dma_addr_t peripheral;
	size_t total=0;
	unsigned width,burst,request;
	if(!state||!sg||!sg_len)return NULL;
	if(pl330_slave_parameters(state,direction,&peripheral,&width,&burst,&request)!=0)return NULL;
	for(unsigned i=0;i<sg_len;i++){
		if(!sg[i].len||sg[i].addr>UINT32_MAX||sg[i].len-1U>UINT32_MAX-sg[i].addr)return NULL;
		if((sg[i].addr&(width-1U))||sg[i].len%width||sg[i].len>SIZE_MAX-total)return NULL;
		total+=sg[i].len;
	}
	if(!(desc=pl330_alloc_desc(chan,sg_len)))return NULL;
	desc->direction=direction;
	desc->request=request;
	desc->width=width;
	desc->burst_len=burst;
	desc->flags=flags;
	desc->length=total;
	for(unsigned i=0;i<sg_len;i++)desc->segments[i]=direction==DMA_MEM_TO_DEV?
		(pl330_segment){.src=sg[i].addr,.dst=peripheral,.length=sg[i].len}:
		(pl330_segment){.src=peripheral,.dst=sg[i].addr,.length=sg[i].len};
	if(pl330_build_mcode(state,desc,NULL)!=0){
		free(desc);
		return NULL;
	}
	return &desc->tx;
}

dma_async_tx_descriptor*pl330_prep_dma_cyclic(
	dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,dma_transfer_direction direction,unsigned flags
){
	pl330_channel*state=pl330_get_channel(chan);
	pl330_desc*desc;
	dma_addr_t peripheral;
	size_t periods;
	unsigned width,burst,request;
	if(!state||!length||!period||length%period||buffer>UINT32_MAX||length-1U>UINT32_MAX-buffer)return NULL;
	if(pl330_slave_parameters(state,direction,&peripheral,&width,&burst,&request)!=0)return NULL;
	if((buffer&(width-1U))||length%width||period%width)return NULL;
	periods=length/period;
	if(!periods||periods>UINT_MAX)return NULL;
	if(!(desc=pl330_alloc_desc(chan,1)))return NULL;
	desc->direction=direction;
	desc->request=request;
	desc->width=width;
	desc->burst_len=burst;
	desc->flags=flags;
	desc->length=length;
	desc->period=period;
	desc->periods=(unsigned)periods;
	desc->cyclic=true;
	desc->segments[0]=direction==DMA_MEM_TO_DEV?
		(pl330_segment){.src=buffer,.dst=peripheral,.length=length}:
		(pl330_segment){.src=peripheral,.dst=buffer,.length=length};
	if(pl330_build_mcode(state,desc,NULL)!=0){
		free(desc);
		return NULL;
	}
	return &desc->tx;
}

int pl330_free_descriptor(dma_async_tx_descriptor*tx){
	pl330_channel*state=NULL;
	if(tx&&tx->chan)state=pl330_get_channel(tx->chan);
	if(!tx||!state)return EINVAL;
	if(tx->cookie!=DMA_COOKIE_INVALID)return EBUSY;
	free((pl330_desc*)tx);
	return 0;
}

dma_cookie_t pl330_submit(dma_async_tx_descriptor*tx){
	pl330_channel*state=NULL;
	pl330_desc*desc=(pl330_desc*)tx;
	pl330*d;
	dma_cookie_t cookie;
	uintn_t flags;
	if(tx&&tx->chan)state=pl330_get_channel(tx->chan);
	if(!state||(d=state->controller)==NULL)return DMA_COOKIE_INVALID;
	flags=spinlock_lock_irqsave(&d->lock);
	if(d->failed||tx->cookie||desc->next){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return DMA_COOKIE_INVALID;
	}
	spinlock_lock(&d->engine.lock);
	cookie=d->engine.next_cookie;
	if(cookie)d->engine.next_cookie=cookie==UINT64_MAX?0:cookie+1U;
	spinlock_unlock(&d->engine.lock);
	if(!cookie){
		spinlock_unlock_irqrestore(&d->lock,flags);
		return DMA_COOKIE_INVALID;
	}
	tx->cookie=cookie;
	pl330_desc_append(&state->pending_head,&state->pending_tail,desc);
	spinlock_unlock_irqrestore(&d->lock,flags);
	return cookie;
}
