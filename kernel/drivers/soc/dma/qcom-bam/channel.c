/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm BAM DMA channel and descriptor handling.
 */

#define TAG "qcom-bam-dma"
#include"qcom-bam.h"

static void bam_append(bam_desc**head,bam_desc**tail,bam_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

static bam_desc*bam_pop(bam_desc**head,bam_desc**tail){
	bam_desc*desc=*head;
	if(!desc)return NULL;
	*head=desc->next;
	if(!*head)*tail=NULL;
	desc->next=NULL;
	return desc;
}

void bam_free_list(bam_desc*head,bool callbacks){
	while(head){
		bam_desc*next=head->next;
		if(callbacks&&head->tx.callback)head->tx.callback(head->tx.callback_param);
		free(head);
		head=next;
	}
}

/* As Linux's vchan: an interrupt only queues finished descriptors, a worker calls back and frees them. */
void bam_retire_locked(bam_channel*channel,bam_desc*head){
	bam_desc*tail;
	if(!head)return;
	for(tail=head;tail->next;tail=tail->next);
	if(channel->retired_tail)channel->retired_tail->next=head;
	else channel->retired_head=head;
	channel->retired_tail=tail;
	(void)queue_work(system_highpri_wq,&channel->retire_work);
}

void bam_retire(bam_channel*channel,bam_desc*head){
	uintn_t flags;
	if(!head)return;
	flags=spinlock_lock_irqsave(&channel->lock);
	bam_retire_locked(channel,head);
	spinlock_unlock_irqrestore(&channel->lock,flags);
}

static bam_desc*bam_retired_take_locked(bam_channel*channel){
	bam_desc*head=channel->retired_head;
	channel->retired_head=channel->retired_tail=NULL;
	return head;
}

void bam_retire_work(work_struct*work){
	bam_channel*channel=container_of_work(work,bam_channel,retire_work);
	bam_desc*head;
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	head=bam_retired_take_locked(channel);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	bam_free_list(head,true);
}

static void bam_apply_config(bam_channel*channel,dma_transfer_direction direction){
	unsigned threshold;
	if(channel->configured&&!channel->bam->controlled_remotely){
		threshold=direction==DMA_DEV_TO_MEM?channel->config.src_maxburst:channel->config.dst_maxburst;
		if(!threshold)threshold=BAM_DEFAULT_THRESHOLD;
		bam_write(channel->bam,0,BAM_DESC_CNT_TRSHLD,threshold);
	}
	channel->config_dirty=false;
}

static unsigned bam_ring_space(const bam_channel*channel){
	return (BAM_RING_ENTRIES-1U)-channel->used;
}

void bam_start_locked(bam_channel*channel){
	bam_device*bam=channel->bam;
	bool kicked=false;
	if(channel->terminating||channel->paused||!channel->fifo)return;
	while(channel->pending_head&&bam_ring_space(channel)){
		bam_desc*desc=channel->pending_head;
		unsigned space;
		unsigned take;
		bool reinitialize;
		if(channel->active_head&&channel->initialized&&channel->hw_direction!=desc->direction)break;
		(void)bam_pop(&channel->pending_head,&channel->pending_tail);
		reinitialize=!channel->initialized||channel->hw_direction!=desc->direction;
		if(reinitialize)bam_init_channel(channel,desc->direction);
		if(channel->config_dirty||(reinitialize&&channel->configured))bam_apply_config(channel,desc->direction);
		space=bam_ring_space(channel);
		take=MIN(space,desc->count-desc->index);
		for(unsigned i=0;i<take;i++){
			bam_hw_desc hw=desc->hw[desc->index+i];
			uint16_t flags=bam_le16(hw.flags);
			if(i+1U==take){
				flags|=BAM_DESC_INT;
				if(desc->index+take==desc->count)flags|=desc->final_flags;
			}
			hw.flags=bam_le16(flags);
			channel->fifo[(channel->tail+i)%BAM_RING_ENTRIES]=hw;
		}
		desc->loaded=take;
		channel->tail=(channel->tail+take)%BAM_RING_ENTRIES;
		channel->used+=take;
		bam_append(&channel->active_head,&channel->active_tail,desc);
		kicked=true;
	}
	if(kicked){
		dma_sync_single_for_device(bam->dev,channel->fifo_dma,BAM_DESC_FIFO_BYTES,DMA_TO_DEVICE);
		mem_barrier();
		bam_write(bam,channel->id,BAM_P_EVNT_REG,channel->tail*sizeof(bam_hw_desc));
	}
}

int bam_alloc_chan(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	bam_device*bam;
	if(!channel||(bam=channel->bam)==NULL)return EINVAL;
	if(channel->fifo)return 0;
	if(!bam_register_valid(bam,channel->id,BAM_P_EVNT_DEST_ADDR))return ERANGE;
	channel->fifo=dma_alloc_coherent(bam->dev,BAM_DESC_FIFO_BYTES,&channel->fifo_dma);
	if(!channel->fifo)return ENOMEM;
	if(channel->fifo_dma>UINT32_MAX){
		dma_free_coherent(bam->dev,BAM_DESC_FIFO_BYTES,channel->fifo,channel->fifo_dma);
		channel->fifo=NULL;
		return EOVERFLOW;
	}
	/* The interrupt of another channel takes it too, to start a transfer. */
	uintn_t flags=spinlock_lock_irqsave(&bam->hw_lock);
	if(!bam->active_channels++&&bam->powered_remotely)bam_reset(bam);
	spinlock_unlock_irqrestore(&bam->hw_lock,flags);
	return 0;
}

int bam_terminate(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	bam_desc*pending;
	bam_desc*active;
	bam_desc*retired;
	bam_desc*late_retired;
	uintn_t flags;
	if(!channel)return EINVAL;
	/* Stop new completions and make every queued callback finish before return. */
	flags=spinlock_lock_irqsave(&channel->lock);
	channel->terminating=true;
	retired=bam_retired_take_locked(channel);
	pending=channel->pending_head;
	active=channel->active_head;
	channel->pending_head=NULL;
	channel->pending_tail=NULL;
	channel->active_head=NULL;
	channel->active_tail=NULL;
	if(channel->initialized)bam_reset_channel(channel);
	bam_write(channel->bam,channel->id,BAM_P_IRQ_CLR,UINT32_MAX);
	channel->paused=false;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	(void)cancel_work_sync(&channel->retire_work);
	flags=spinlock_lock_irqsave(&channel->lock);
	late_retired=bam_retired_take_locked(channel);
	channel->terminating=false;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	bam_free_list(retired,false);
	bam_free_list(late_retired,false);
	bam_free_list(active,false);
	bam_free_list(pending,false);
	return 0;
}

void bam_free_chan(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	bam_device*bam;
	uint32_t value;
	if(!channel||(bam=channel->bam)==NULL)return;
	(void)bam_terminate(chan);
	(void)cancel_work_sync(&channel->retire_work);
	uintn_t flags=spinlock_lock_irqsave(&bam->hw_lock);
	value=bam_read(bam,0,BAM_IRQ_SRCS_MSK_EE)&~BIT(chan->id);
	bam_write(bam,0,BAM_IRQ_SRCS_MSK_EE,value);
	bam_write(bam,chan->id,BAM_P_IRQ_EN,0);
	if(bam->active_channels&&!--bam->active_channels&&bam->powered_remotely){
		value=bam_read(bam,0,BAM_CTRL)|BAM_SW_RST;
		bam_write(bam,0,BAM_CTRL,value);
	}
	spinlock_unlock_irqrestore(&bam->hw_lock,flags);
	if(channel->fifo)dma_free_coherent(bam->dev,BAM_DESC_FIFO_BYTES,channel->fifo,channel->fifo_dma);
	channel->fifo=NULL;
	channel->fifo_dma=UINT64_MAX;
	channel->configured=false;
}

int bam_config(dma_chan*chan,const dma_slave_config*config){
	bam_channel*channel=chan?chan->private:NULL;
	bool unsupported_width;
	bool unsupported_burst;
	uintn_t flags;
	if(!channel||!config)return EINVAL;
	unsupported_width=(config->src_addr_width&&config->src_addr_width!=DMA_SLAVE_BUSWIDTH_4_BYTES)||
		(config->dst_addr_width&&config->dst_addr_width!=DMA_SLAVE_BUSWIDTH_4_BYTES);
	unsupported_burst=config->src_maxburst>UINT16_MAX||config->dst_maxburst>UINT16_MAX;
	if(unsupported_width||unsupported_burst)return ENOTSUP;
	flags=spinlock_lock_irqsave(&channel->lock);
	channel->config=*config;
	channel->configured=true;
	channel->config_dirty=true;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return 0;
}

dma_async_tx_descriptor*bam_prep_slave_sg(
	dma_chan*chan,
	const dma_sg*sg,
	unsigned sg_len,
	dma_transfer_direction direction,
	unsigned flags
){
	bam_channel*channel=chan?chan->private:NULL;
	bam_desc*desc;
	size_t allocation;
	size_t total=0;
	unsigned count=0;
	unsigned at=0;
	if(!channel||(direction!=DMA_MEM_TO_DEV&&direction!=DMA_DEV_TO_MEM))return NULL;
	for(unsigned i=0;i<sg_len;i++){
		size_t pieces=sg[i].len/BAM_MAX_DESC_BYTES+(sg[i].len%BAM_MAX_DESC_BYTES!=0);
		bool invalid_address=sg[i].addr>UINT32_MAX||sg[i].len-1U>UINT32_MAX-sg[i].addr;
		bool invalid_length=pieces>UINT_MAX-count||sg[i].len>SIZE_MAX-total;
		if(!sg[i].len||invalid_address||invalid_length)return NULL;
		count+=(unsigned)pieces;
		total+=sg[i].len;
	}
	if(!count||(size_t)count>(SIZE_MAX-sizeof(*desc))/sizeof(desc->hw[0]))return NULL;
	allocation=sizeof(*desc)+(size_t)count*sizeof(desc->hw[0]);
	desc=zalloc(allocation);
	if(unlikely(!desc))return NULL;
	desc->tx.chan=chan;
	desc->direction=direction;
	desc->length=total;
	desc->count=count;
	if(flags&DMA_PREP_FENCE)desc->final_flags|=BAM_DESC_NWD;
	if(flags&DMA_PREP_INTERRUPT)desc->final_flags|=BAM_DESC_EOT;
	for(unsigned i=0;i<sg_len;i++){
		dma_addr_t address=sg[i].addr;
		size_t left=sg[i].len;
		while(left){
			unsigned length=(unsigned)MIN(left,(size_t)BAM_MAX_DESC_BYTES);
			desc->hw[at].address=bam_le32((uint32_t)address);
			desc->hw[at].size=bam_le16((uint16_t)length);
			if(flags&DMA_PREP_CMD)desc->hw[at].flags=bam_le16(BAM_DESC_CMD);
			address+=length;
			left-=length;
			at++;
		}
	}
	return &desc->tx;
}

dma_cookie_t bam_submit(dma_async_tx_descriptor*tx){
	bam_channel*channel=tx&&tx->chan?tx->chan->private:NULL;
	bam_device*bam;
	bam_desc*desc=(bam_desc*)tx;
	dma_cookie_t cookie;
	uintn_t flags;
	if(!channel||(bam=channel->bam)==NULL||tx->cookie)return DMA_COOKIE_INVALID;
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->terminating){
		spinlock_unlock_irqrestore(&channel->lock,flags);
		return DMA_COOKIE_INVALID;
	}
	spinlock_lock(&bam->engine.lock);
	cookie=bam->engine.next_cookie++;
	if(!cookie)cookie=bam->engine.next_cookie++;
	spinlock_unlock(&bam->engine.lock);
	tx->cookie=cookie;
	bam_append(&channel->pending_head,&channel->pending_tail,desc);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return cookie;
}

int bam_free_descriptor(dma_async_tx_descriptor*tx){
	bam_channel*channel=tx&&tx->chan?tx->chan->private:NULL;
	if(!channel||!channel->bam)return EINVAL;
	if(tx->cookie!=DMA_COOKIE_INVALID)return EBUSY;
	free((bam_desc*)tx);
	return 0;
}

void bam_issue_pending(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	uintn_t flags;
	if(!channel)return;
	flags=spinlock_lock_irqsave(&channel->lock);
	bam_start_locked(channel);
	spinlock_unlock_irqrestore(&channel->lock,flags);
}

int bam_pause(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	uintn_t flags;
	if(!channel)return EINVAL;
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->initialized)bam_write(channel->bam,chan->id,BAM_P_HALT,1);
	channel->paused=true;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return 0;
}

int bam_resume(dma_chan*chan){
	bam_channel*channel=chan?chan->private:NULL;
	uintn_t flags;
	if(!channel)return EINVAL;
	flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->initialized)bam_write(channel->bam,chan->id,BAM_P_HALT,0);
	channel->paused=false;
	bam_start_locked(channel);
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return 0;
}

dma_status bam_tx_status(dma_chan*chan,dma_cookie_t cookie,dma_tx_state*state){
	bam_channel*channel=chan?chan->private:NULL;
	bam_desc*desc;
	dma_status status=DMA_TX_UNKNOWN;
	uintn_t flags;
	if(!channel||!cookie)return DMA_TX_UNKNOWN;
	flags=spinlock_lock_irqsave(&channel->lock);
	for(desc=channel->pending_head;desc;desc=desc->next)if(desc->tx.cookie==cookie)break;
	if(!desc)for(desc=channel->active_head;desc;desc=desc->next)if(desc->tx.cookie==cookie)break;
	if(desc){
		status=channel->paused?DMA_TX_PAUSED:DMA_TX_IN_PROGRESS;
		if(state){
			size_t done=0;
			for(unsigned i=0;i<desc->index;i++)done+=bam_le16(desc->hw[i].size);
			state->transferred=done;
			state->residue=desc->length-done;
		}
	}else if(channel->error_first&&cookie>=channel->error_first&&cookie<=channel->error_last)status=DMA_TX_ERROR;
	else if(channel->completed_cookie&&cookie<=channel->completed_cookie)status=DMA_TX_COMPLETE;
	spinlock_unlock_irqrestore(&channel->lock,flags);
	return status;
}
