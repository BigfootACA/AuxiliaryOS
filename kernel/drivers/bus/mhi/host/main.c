/* SPDX-License-Identifier: GPL-2.0-only */

#include"internal.h"

int mhi_read_reg(mhi_controller*c,uint32_t off,uint32_t*value){
	int r;
	if((off&3)||off>c->reg_len-4)return ERANGE;
	r=c->read_reg(c,off,value);
	if(!r&&*value==UINT32_MAX)return ENODEV;
	return r;
}

int mhi_write_reg(mhi_controller*c,uint32_t off,uint32_t value){
	if((off&3)||off>c->reg_len-4)return ERANGE;
	__sync_synchronize();
	mem_barrier();
	return c->write_reg(c,off,value);
}

int mhi_write_db(mhi_controller*c,uint32_t off,uint64_t value){
	int r;
	if(off>c->reg_len-8)return ERANGE;
	/*
	 * Like Linux writel(): ring elements and contexts must reach memory
	 * before the device sees the doorbell, or it fetches stale entries.
	 */
	mem_barrier();
	if((r=mhi_write_reg(c,off+4,value>>32)))return r;
	return mhi_write_reg(c,off,value);
}

bool mhi_is_ready(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	bool ready;
	if(!h||mutex_lock(&h->lock))return false;
	ready=h->phase==MHI_BOOT_RUNNING;
	mutex_unlock(&h->lock);
	return ready;
}

bool mhi_is_quiesced(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	bool stopped;
	if(!h)return true;
	if(mutex_lock(&h->lock))return false;
	stopped=!h->started;
	mutex_unlock(&h->lock);
	return stopped;
}

unsigned mhi_get_free_desc_count(mhi_controller*c,unsigned channel){
	mhi_host*h=c?c->host:NULL;
	unsigned count=0;
	if(!h||channel>=h->max_chan||mutex_lock(&h->lock))return 0;
	mhi_chan*ch=&h->channels[channel];
	if(h->phase==MHI_BOOT_RUNNING&&ch->state==2)
		count=(ch->ring.rp+ch->ring.elements-ch->ring.wp-1)%ch->ring.elements;
	mutex_unlock(&h->lock);
	return count;
}

int mhi_prepare_for_transfer(mhi_controller*c,unsigned channel,mhi_xfer_cb cb){
	mhi_host*h=c?c->host:NULL;
	mhi_chan*ch;
	mhi_ring*ring;
	mhi_context*ctx;
	int r;
	if(!h||channel>=h->max_chan||!cb)return EINVAL;
	if((r=mutex_lock(&h->lock)))return r;
	ch=&h->channels[channel];
	ring=&h->command;
	if(h->phase!=MHI_BOOT_RUNNING){r=ENOTCONN;goto out;}
	if(!ch->config.name||!(ch->config.ee_mask&BIT(h->ee))){r=ENODEV;goto out;}
	if(ch->state){r=EBUSY;goto out;}
	if(mhi_next(ring,ring->wp)==ring->rp){r=EAGAIN;goto out;}
	ctx=h->chan_ctxt.buf;
	ctx[channel].config=htole32((2U<<8)|1);
	ch->callback=cb;
	ch->state=1;
	ch->deadline=timer_read_milliseconds()+c->timeout_ms;
	ring->base[ring->wp]=(mhi_ring_element){.dword={0,htole32((channel<<24)|(MHI_CMD_START_CHAN<<16))}};
	ring->wp=mhi_next(ring,ring->wp);
	ctx=h->cmd_ctxt.buf;
	ctx->wp=htole64(mhi_ring_ptr(ring,ring->wp));
	dev_debug(c->cntrl_dev,"MHI start channel %u queued (ee %u state %u)",channel,h->ee,h->state);
	if((r=mhi_write_db(c,CRDB,mhi_ring_ptr(ring,ring->wp))))mhi_fail(h,r);
out:
	mutex_unlock(&h->lock);
	return r;
}

int mhi_queue_buf(mhi_controller*c,unsigned channel,void*buf,size_t len,void*cookie){
	mhi_host*h=c?c->host:NULL;
	mhi_chan*ch;
	mhi_ring*ring;
	mhi_buf_info*info;
	mhi_context*ctx;
	int r;
	if(!h||channel>=h->max_chan||!buf||!len||len>UINT16_MAX)return EINVAL;
	if((r=mutex_lock(&h->lock)))return r;
	ch=&h->channels[channel];
	ring=&ch->ring;
	if(h->phase!=MHI_BOOT_RUNNING){r=ENOTCONN;goto out;}
	if(ch->state!=2){r=EAGAIN;goto out;}
	if(mhi_next(ring,ring->wp)==ring->rp){r=EAGAIN;goto out;}
	info=&ch->buffers[ring->wp];
	if((r=mhi_alloc_buf(c,&info->bounce,len))){
		if(info->bounce.buf)mhi_fail(h,r);
		goto out;
	}
	info->buf=buf,info->len=len,info->cookie=cookie;
	if(ch->config.dir==DMA_TO_DEVICE)memcpy(info->bounce.buf,buf,len);
	ring->base[ring->wp]=(mhi_ring_element){
		.ptr=htole64(info->bounce.dma),.dword={htole32(len),htole32((2U<<16)|BIT(9))},
	};
	ring->wp=mhi_next(ring,ring->wp);
	ctx=h->chan_ctxt.buf;
	ctx[channel].wp=htole64(mhi_ring_ptr(ring,ring->wp));
	/* Published buffers remain owned until reset even if a doorbell fails. */
	if((r=mhi_write_db(c,h->chdb+channel*8,mhi_ring_ptr(ring,ring->wp))))mhi_fail(h,r);
	r=0;
out:
	mutex_unlock(&h->lock);
	return r;
}

static int mhi_process_cmd_event(mhi_controller*c,const mhi_ring_element*event){
	mhi_host*h=c->host;
	mhi_ring*ring=&h->command;
	unsigned index,channel;
	int r;
	if((r=mhi_ring_index(ring,le64toh(event->ptr),&index)))return r;
	if(index!=ring->rp||ring->rp==ring->wp)return EBADMSG;
	channel=le32toh(ring->base[index].dword[1])>>24;
	if(channel>=h->max_chan||h->channels[channel].state!=1)return EBADMSG;
	if((le32toh(event->dword[0])>>24)!=1)return EIO;
	h->channels[channel].state=2;
	ring->rp=mhi_next(ring,ring->rp);
	return 0;
}

static int mhi_process_tx_event(mhi_controller*c,unsigned event_ring,const mhi_ring_element*event){
	mhi_host*h=c->host;
	unsigned channel=le32toh(event->dword[1])>>24;
	unsigned code=le32toh(event->dword[0])>>24;
	size_t length=le32toh(event->dword[0])&0xffffU;
	mhi_chan*ch;
	mhi_ring*ring;
	unsigned last,pending,distance;
	int r;
	if(channel>=h->max_chan)return EBADMSG;
	ch=&h->channels[channel];
	ring=&ch->ring;
	if(ch->state!=2||ch->config.event_ring!=event_ring)return EBADMSG;
	if(code==5||code==6)return mhi_write_db(c,h->chdb+channel*8,mhi_ring_ptr(ring,ring->wp));
	if(code!=2&&code!=3&&code!=4)return EBADMSG;
	if((r=mhi_ring_index(ring,le64toh(event->ptr),&last)))return r;
	pending=(ring->wp+ring->elements-ring->rp)%ring->elements;
	distance=(last+ring->elements-ring->rp)%ring->elements;
	if(distance>=pending||length>ch->buffers[last].len)return EBADMSG;
	for(unsigned n=0;n<=distance;n++){
		mhi_buf_info*info=&ch->buffers[ring->rp];
		size_t done=n==distance?length:info->len;
		mhi_result result={
			.buf_addr=info->buf,.cookie=info->cookie,.bytes_xferd=done,
			.transaction_status=code==3&&n==distance?EOVERFLOW:0,
		};
		if(!info->buf)return EBADMSG;
		if(ch->config.dir==DMA_FROM_DEVICE)memcpy(info->buf,info->bounce.buf,done);
		if((r=mhi_free_buf(c,&info->bounce)))return r;
		*info=(mhi_buf_info){0};
		ring->rp=mhi_next(ring,ring->rp);
		mutex_unlock(&h->lock);
		ch->callback(c,channel,&result);
		(void)mutex_lock_uninterruptible(&h->lock);
		if(h->phase==MHI_BOOT_ERROR)return h->error;
	}
	return 0;
}

/*
 * As Linux mhi_pm_m0_transition: on every M0 in mission mode, ring the event
 * rings, device wake and a non-empty command ring, so a new image sees them.
 */
int mhi_ring_m0_doorbells(mhi_controller*c){
	mhi_host*h=c->host;
	int r;
	for(unsigned i=0;i<h->num_events;i++){
		mhi_ring*ring=&h->events[i].ring;
		r=mhi_write_db(c,h->erdb+i*8,mhi_ring_ptr(ring,ring->wp));
		if(r)
			return r;
	}
	r=mhi_write_db(c,h->chdb+MHI_DEV_WAKE_DB*8,1);
	if(r)
		return r;
	if(h->command.rp!=h->command.wp)
		r=mhi_write_db(c,CRDB,mhi_ring_ptr(&h->command,h->command.wp));
	return r;
}

static int mhi_process_event(mhi_controller*c,unsigned ring,const mhi_ring_element*event){
	mhi_host*h=c->host;
	unsigned type=(le32toh(event->dword[1])>>16)&0xff;
	unsigned value=le32toh(event->dword[0])>>24;
	if(type!=MHI_PKT_TYPE_TX_EVENT)
		dev_debug(c->cntrl_dev,"MHI event ring %u type %#x value %u (ee %u state %u)",
			ring,type,value,h->ee,h->state);
	switch(type){
		case MHI_PKT_TYPE_STATE_CHANGE_EVENT:
			if(value==MHI_STATE_SYS_ERR)return EIO;
			if(value>MHI_STATE_BHI)return EBADMSG;
			h->state=value;
			if(value==MHI_STATE_M0&&(h->ee==MHI_EE_AMSS||h->ee==MHI_EE_WFW))
				return mhi_ring_m0_doorbells(c);
			return 0;
		case MHI_PKT_TYPE_EE_EVENT:
			if(value>MHI_EE_FP)return EIO;
			h->ee=value;
			/*
			 * Mission mode is seen in the EE register before this event, so
			 * channel starts may predate it; like Linux, ring again now.
			 */
			if((value==MHI_EE_AMSS||value==MHI_EE_WFW)&&h->state==MHI_STATE_M0)
				return mhi_ring_m0_doorbells(c);
			return 0;
		case MHI_PKT_TYPE_CMD_COMPLETION_EVENT:return mhi_process_cmd_event(c,event);
		case MHI_PKT_TYPE_TX_EVENT:return mhi_process_tx_event(c,ring,event);
		default:return EBADMSG;
	}
}

int mhi_process_events(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	volatile mhi_context*ctx;
	uint64_t now=timer_read_milliseconds();
	int r;
	if(!h||!h->prepared)return EINVAL;
	if((r=mutex_lock(&h->lock)))return r;
	if((r=mhi_boot_step(c,now)))goto out;
	if(h->phase==MHI_BOOT_RDDM)goto out;
	if(!h->mmio)goto out;
	ctx=h->event_ctxt.buf;
	for(unsigned i=0;i<h->num_events;i++){
		mhi_ring*ring=&h->events[i].ring;
		unsigned producer;
		uint64_t ptr=le64toh(ctx[i].rp);
		if((r=mhi_ring_index(ring,ptr,&producer)))goto fail;
		__sync_synchronize();
		mem_barrier();
		while(ring->rp!=producer){
			mhi_ring_element event=ring->base[ring->rp];
			ring->rp=mhi_next(ring,ring->rp);
			ring->wp=mhi_next(ring,ring->wp);
			ctx[i].wp=htole64(mhi_ring_ptr(ring,ring->wp));
			if((r=mhi_write_db(c,h->erdb+i*8,mhi_ring_ptr(ring,ring->wp))))goto fail;
			if((r=mhi_process_event(c,i,&event)))goto fail;
		}
	}
	for(unsigned i=0;i<h->max_chan;i++)
		if(h->channels[i].state==1&&now>=h->channels[i].deadline){r=ETIMEDOUT;goto fail;}
	goto out;
fail:
	mhi_fail(h,r);
out:
	mutex_unlock(&h->lock);
	return r;
}

void mhi_debug_state(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	volatile mhi_context*ctx;
	if(!h||!h->prepared||mutex_lock(&h->lock))
		return;
	dev_debug(c->cntrl_dev,"MHI phase %u ee %u state %u error %d",h->phase,h->ee,h->state,h->error);
	ctx=h->cmd_ctxt.buf;
	if(ctx)
		dev_debug(c->cntrl_dev,"MHI command host rp %u wp %u ctx rp %#llx wp %#llx",
			h->command.rp,h->command.wp,
			(unsigned long long)le64toh(ctx->rp),(unsigned long long)le64toh(ctx->wp));
	ctx=h->event_ctxt.buf;
	for(unsigned i=0;ctx&&i<h->num_events;i++)
		dev_debug(c->cntrl_dev,"MHI event %u host rp %u wp %u ctx rp %#llx wp %#llx",
			i,h->events[i].ring.rp,h->events[i].ring.wp,
			(unsigned long long)le64toh(ctx[i].rp),(unsigned long long)le64toh(ctx[i].wp));
	ctx=h->chan_ctxt.buf;
	for(unsigned i=0;ctx&&i<h->max_chan;i++){
		mhi_chan*ch=&h->channels[i];
		if(!ch->state)
			continue;
		dev_debug(c->cntrl_dev,"MHI channel %u state %u config %#x host rp %u wp %u ctx rp %#llx wp %#llx",
			i,ch->state,le32toh(ctx[i].config),ch->ring.rp,ch->ring.wp,
			(unsigned long long)le64toh(ctx[i].rp),(unsigned long long)le64toh(ctx[i].wp));
	}
	mutex_unlock(&h->lock);
}
