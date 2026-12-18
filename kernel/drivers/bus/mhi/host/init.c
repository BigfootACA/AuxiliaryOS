/* SPDX-License-Identifier: GPL-2.0-only */

#include"internal.h"

static bool mhi_elements_valid(unsigned elements){
	return elements>=2&&elements<=4096&&!(elements&(elements-1));
}

int mhi_alloc_buf(mhi_controller*c,mhi_buf*buf,size_t len){
	if(!len||buf->buf)return EINVAL;
	buf->buf=dma_alloc_coherent(c->cntrl_dev,len,&buf->dma);
	if(!buf->buf)return ENOMEM;
	buf->len=len;
	memset(buf->buf,0,len);
	if(buf->dma<c->iova_start||buf->dma>c->iova_stop||len-1>c->iova_stop-buf->dma)
		return ERANGE;
	return 0;
}

int mhi_free_buf(mhi_controller*c,mhi_buf*buf){
	int r;
	if(!buf->buf)return 0;
	r=dma_free_coherent_checked(c->cntrl_dev,buf->len,buf->buf,buf->dma);
	if(!r)*buf=(mhi_buf){0};
	return r;
}

int mhi_alloc_ring(mhi_controller*c,mhi_ring*ring,unsigned elements){
	size_t len=elements*sizeof(mhi_ring_element),offset;
	int r;
	if(!mhi_elements_valid(elements))return EINVAL;
	if((r=mhi_alloc_buf(c,&ring->allocation,len*2-1)))return r;
	offset=(-ring->allocation.dma)&(len-1);
	ring->base=(void*)((uint8_t*)ring->allocation.buf+offset);
	ring->dma=ring->allocation.dma+offset;
	ring->elements=elements;
	return 0;
}

int mhi_free_ring(mhi_controller*c,mhi_ring*ring){
	int r=mhi_free_buf(c,&ring->allocation);
	if(!r)*ring=(mhi_ring){0};
	return r;
}

int mhi_ring_index(const mhi_ring*ring,uint64_t ptr,unsigned*index){
	uint64_t offset;
	if(!ring->base||ptr<ring->dma)return EBADMSG;
	offset=ptr-ring->dma;
	if(offset%sizeof(mhi_ring_element)||offset/sizeof(mhi_ring_element)>=ring->elements)
		return EBADMSG;
	*index=offset/sizeof(mhi_ring_element);
	return 0;
}

void mhi_set_context(mhi_context*ctx,const mhi_ring*ring){
	ctx->rbase=htole64(ring->dma);
	ctx->rlen=htole64(ring->elements*sizeof(mhi_ring_element));
	ctx->rp=ctx->rbase;
	ctx->wp=htole64(mhi_ring_ptr(ring,ring->wp));
}

int mhi_register_controller(mhi_controller*c,const mhi_controller_config*config){
	mhi_host*h;
	if(!c||c->host||!c->cntrl_dev||!c->read_reg||!c->write_reg||!c->reset||
		c->reg_len<0xb0||c->reg_len>UINT32_MAX||c->iova_start>=c->iova_stop||
		!config||!config->max_channels||config->max_channels>256||
		!config->num_channels||!config->ch_cfg||!config->num_events||
		config->num_events>255||!config->event_cfg)return EINVAL;
	for(unsigned i=0;i<config->num_channels;i++){
		const mhi_channel_config*ch=&config->ch_cfg[i];
		if(ch->num>=config->max_channels||ch->num==MHI_DEV_WAKE_DB||!ch->name||
			!mhi_elements_valid(ch->num_elements)||ch->event_ring>=config->num_events||
			(ch->dir!=DMA_TO_DEVICE&&ch->dir!=DMA_FROM_DEVICE)||!ch->ee_mask)return EINVAL;
		for(unsigned j=0;j<i;j++)if(ch->num==config->ch_cfg[j].num)return EEXIST;
	}
	for(unsigned i=0;i<config->num_events;i++)
		if(!mhi_elements_valid(config->event_cfg[i].num_elements)||
			config->event_cfg[i].irq_moderation_ms>UINT16_MAX)return EINVAL;
	if(!(h=zalloc(sizeof(*h))))return ENOMEM;
	h->max_chan=config->max_channels;
	h->num_events=config->num_events;
	h->channels=calloc(h->max_chan,sizeof(*h->channels));
	h->events=calloc(h->num_events,sizeof(*h->events));
	if(!h->channels||!h->events){free(h->channels);free(h->events);free(h);return ENOMEM;}
	for(unsigned i=0;i<config->num_channels;i++)
		h->channels[config->ch_cfg[i].num].config=config->ch_cfg[i];
	for(unsigned i=0;i<h->num_events;i++)h->events[i].config=config->event_cfg[i];
	mutex_init(&h->lock,"mhi");
	if(!c->timeout_ms)c->timeout_ms=10000;
	if(!c->seg_len)c->seg_len=512*1024;
	if(!c->sbl_size)c->sbl_size=512*1024;
	c->host=h;
	return 0;
}

int mhi_prepare_for_power_up(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	mhi_context*ctx;
	int r;
	if(!h)return EINVAL;
	if(h->prepared||h->chan_ctxt.buf||h->error)return EBUSY;
	if((r=mhi_alloc_buf(c,&h->chan_ctxt,h->max_chan*sizeof(mhi_context))))goto fail;
	if((r=mhi_alloc_buf(c,&h->event_ctxt,h->num_events*sizeof(mhi_context))))goto fail;
	if((r=mhi_alloc_buf(c,&h->cmd_ctxt,sizeof(mhi_context))))goto fail;
	if((r=mhi_alloc_ring(c,&h->command,32)))goto fail;
	if(c->rddm_size&&(r=mhi_rddm_alloc(c)))goto fail;
	mhi_set_context(h->cmd_ctxt.buf,&h->command);
	ctx=h->chan_ctxt.buf;
	for(unsigned i=0;i<h->max_chan;i++){
		mhi_chan*ch=&h->channels[i];
		if(!ch->config.name)continue;
		if((r=mhi_alloc_ring(c,&ch->ring,ch->config.num_elements)))goto fail;
		ch->buffers=calloc(ch->ring.elements,sizeof(*ch->buffers));
		if(!ch->buffers){r=ENOMEM;goto fail;}
		ctx[i].config=htole32(2U<<8);
		ctx[i].type=htole32(ch->config.dir==DMA_TO_DEVICE?1:2);
		ctx[i].index=htole32(ch->config.event_ring);
		mhi_set_context(&ctx[i],&ch->ring);
	}
	ctx=h->event_ctxt.buf;
	for(unsigned i=0;i<h->num_events;i++){
		mhi_event*event=&h->events[i];
		if((r=mhi_alloc_ring(c,&event->ring,event->config.num_elements)))goto fail;
		event->ring.wp=event->ring.elements-1;
		ctx[i].config=htole32(event->config.irq_moderation_ms<<16);
		ctx[i].type=htole32(1);
		ctx[i].index=htole32(event->config.irq);
		mhi_set_context(&ctx[i],&event->ring);
	}
	h->prepared=true;
	h->phase=MHI_BOOT_OFF;
	h->error=0;
	return 0;
fail:
	(void)mhi_power_down(c);
	return r;
}

int mhi_init_mmio(mhi_controller*c){
	mhi_host*h=c->host;
	uint32_t cfg;
	unsigned channels=h->max_chan>128?h->max_chan:128;
	int r;
	if((r=mhi_read_reg(c,CHDBOFF,&h->chdb))||
		(r=mhi_read_reg(c,ERDBOFF,&h->erdb)))return r;
	if((h->chdb&7)||(h->erdb&7)||h->chdb<0xb0||h->erdb<0xb0||
		h->chdb>c->reg_len||channels*8>c->reg_len-h->chdb||
		h->erdb>c->reg_len||h->num_events*8>c->reg_len-h->erdb)return ERANGE;
	if((r=mhi_write_db(c,CCABAP,h->chan_ctxt.dma))||
		(r=mhi_write_db(c,ECABAP,h->event_ctxt.dma))||
		(r=mhi_write_db(c,CRCBAP,h->cmd_ctxt.dma))||
		(r=mhi_write_db(c,MHICTRLBASE,c->iova_start))||
		(r=mhi_write_db(c,MHICTRLLIMIT,c->iova_stop))||
		(r=mhi_write_db(c,MHIDATABASE,c->iova_start))||
		(r=mhi_write_db(c,MHIDATALIMIT,c->iova_stop))||
		(r=mhi_read_reg(c,MHICFG,&cfg)))return r;
	cfg=(cfg&0xffffU)|(h->num_events<<16);
	if((r=mhi_write_reg(c,MHICFG,cfg)))return r;
	for(unsigned i=0;i<h->num_events;i++){
		mhi_ring*ring=&h->events[i].ring;
		if((r=mhi_write_db(c,h->erdb+i*8,mhi_ring_ptr(ring,ring->wp))))return r;
	}
	if((r=mhi_write_db(c,h->chdb+MHI_DEV_WAKE_DB*8,1)))return r;
	if((r=mhi_read_reg(c,MHICTRL,&cfg)))return r;
	if((r=mhi_write_reg(c,MHICTRL,(cfg&~0xff00U)|(MHI_STATE_M0<<8))))return r;
	h->mmio=true;
	return 0;
}

static int power_down(mhi_controller*c,bool graceful){
	mhi_host*h=c?c->host:NULL;
	int first=0,r;
	if(!h)return EINVAL;
	if(!graceful&&!c->stop_dma)return EOPNOTSUPP;
	if((r=mutex_lock(&h->lock)))return r;
	h->phase=MHI_BOOT_OFF;
	if(h->started){
		r=graceful?c->reset(c):c->stop_dma(c);
		if(r){mhi_fail(h,r);mutex_unlock(&h->lock);return r;}
		h->started=false;
	}
	for(unsigned i=0;i<h->max_chan;i++){
		mhi_chan*ch=&h->channels[i];
		bool retained=false;
		ch->state=0;
		if(ch->buffers)for(unsigned j=0;j<ch->ring.elements;j++){
			mhi_buf_info*info=&ch->buffers[j];
			if(info->buf){
				mhi_result result={.buf_addr=info->buf,.cookie=info->cookie,.transaction_status=ENOTCONN};
				info->buf=NULL;
				mutex_unlock(&h->lock);
				ch->callback(c,i,&result);
				(void)mutex_lock_uninterruptible(&h->lock);
			}
			if((r=mhi_free_buf(c,&info->bounce))){retained=true;if(!first)first=r;}
		}
		if(retained)continue;
		free(ch->buffers),ch->buffers=NULL;
		if((r=mhi_free_ring(c,&ch->ring))&&!first)first=r;
	}
	for(unsigned i=0;i<h->num_events;i++)
		if((r=mhi_free_ring(c,&h->events[i].ring))&&!first)first=r;
	if((r=mhi_free_ring(c,&h->command))&&!first)first=r;
	if((r=mhi_free_firmware(c))&&!first)first=r;
	mhi_rddm_free(c);
	if((r=mhi_free_buf(c,&h->chan_ctxt))&&!first)first=r;
	if((r=mhi_free_buf(c,&h->event_ctxt))&&!first)first=r;
	if((r=mhi_free_buf(c,&h->cmd_ctxt))&&!first)first=r;
	h->prepared=false;
	h->mmio=false;
	h->error=first;
	mutex_unlock(&h->lock);
	return first;
}

int mhi_power_down(mhi_controller*c){
	return power_down(c,true);
}

int mhi_power_down_forced(mhi_controller*c){
	return power_down(c,false);
}

int mhi_unregister_controller(mhi_controller*c){
	mhi_host*h=c?c->host:NULL;
	int r;
	if(!h)return EINVAL;
	if((r=mhi_power_down(c)))return r;
	free(h->channels);
	free(h->events);
	free(h);
	c->host=NULL;
	return 0;
}
