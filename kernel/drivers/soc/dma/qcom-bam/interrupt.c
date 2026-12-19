/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm BAM DMA interrupt completion handling.
 */

#define TAG "qcom-bam-dma"
#include"qcom-bam.h"

static void bam_irq_append(bam_desc**head,bam_desc**tail,bam_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

static bam_desc*bam_irq_pop(bam_desc**head,bam_desc**tail){
	bam_desc*desc=*head;
	if(!desc)return NULL;
	*head=desc->next;
	if(!*head)*tail=NULL;
	desc->next=NULL;
	return desc;
}

static void bam_irq_prepend(bam_desc**head,bam_desc**tail,bam_desc*desc){
	desc->next=*head;
	*head=desc;
	if(!*tail)*tail=desc;
}

static void bam_mark_errors(bam_channel*channel,bam_desc**done,bam_desc**done_tail){
	bam_desc*desc;
	while((desc=bam_irq_pop(&channel->active_head,&channel->active_tail))){
		if(!channel->error_first)channel->error_first=desc->tx.cookie;
		channel->error_last=desc->tx.cookie;
		bam_irq_append(done,done_tail,desc);
	}
	if(channel->initialized)bam_reset_channel(channel);
}

static void bam_process_channel(bam_channel*channel){
	bam_device*bam=channel->bam;
	bam_desc*done=NULL;
	bam_desc*done_tail=NULL;
	bam_desc*desc;
	unsigned offset;
	unsigned available;
	uintn_t flags=spinlock_lock_irqsave(&channel->lock);
	if(channel->terminating){
		spinlock_unlock_irqrestore(&channel->lock,flags);
		return;
	}
	uint32_t status=bam_read(bam,channel->id,BAM_P_IRQ_STTS);
	bam_write(bam,channel->id,BAM_P_IRQ_CLR,status);
	offset=(bam_read(bam,channel->id,BAM_P_SW_OFSTS)&BAM_PIPE_OFFSET_MASK)/sizeof(bam_hw_desc);
	offset%=BAM_RING_ENTRIES;
	available=offset>=channel->head?offset-channel->head:BAM_RING_ENTRIES-channel->head+offset;
	available=MIN(available,channel->used);
	while((desc=channel->active_head)&&available>=desc->loaded){
		(void)bam_irq_pop(&channel->active_head,&channel->active_tail);
		available-=desc->loaded;
		channel->used-=desc->loaded;
		channel->head=(channel->head+desc->loaded)%BAM_RING_ENTRIES;
		desc->index+=desc->loaded;
		desc->loaded=0;
		if(desc->index==desc->count){
			channel->completed_cookie=desc->tx.cookie;
			bam_irq_append(&done,&done_tail,desc);
		}else bam_irq_prepend(&channel->pending_head,&channel->pending_tail,desc);
	}
	if(status&(BAM_PIPE_IRQ_ERROR|BAM_PIPE_IRQ_OUT_DESC))bam_mark_errors(channel,&done,&done_tail);
	bam_start_locked(channel);
	/* Publish while still serialized with terminate; it can then drain this work. */
	bam_retire_locked(channel,done);
	spinlock_unlock_irqrestore(&channel->lock,flags);
}

bool bam_irq(unsigned irq,void*arg){
	bam_device*bam=arg;
	uint32_t sources;
	uint32_t global;
	bool handled=false;
	(void)irq;
	if(!bam)return false;
	sources=bam_read(bam,0,BAM_IRQ_SRCS_EE);
	for(unsigned i=0;i<bam->channel_count;i++)if((sources&BIT(i))&&bam_register_valid(bam,i,BAM_P_EVNT_DEST_ADDR)){
		bam_process_channel(&bam->channels[i]);
		handled=true;
	}
	if(sources&BAM_IRQ_BIT){
		global=bam_read(bam,0,BAM_IRQ_STTS);
		bam_write(bam,0,BAM_IRQ_CLR,global);
		if(global&BAM_GLOBAL_IRQ_MASK)dev_error(bam->dev,"BAM global error %#x",global);
		handled=true;
	}
	return handled;
}
