/* SPDX-License-Identifier: ISC */
/* Copyright (c) 2005-2011 Atheros Communications Inc.
 * Copyright (c) 2011-2017 Qualcomm Atheros, Inc.
 * Copyright (c) 2018 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include"ce.h"

#define CE_BASE 0x240000U
#define CE_STRIDE 0x1000U
#define CE_MASK ((UINT64_C(1)<<35)-1)

static int rd(struct ath10k_ce*c,unsigned p,unsigned reg,uint32_t*v){
	return c->read(c->priv,CE_BASE+p*CE_STRIDE+reg,v);
}
static int wr(struct ath10k_ce*c,unsigned p,unsigned reg,uint32_t v){
	return c->write(c->priv,CE_BASE+p*CE_STRIDE+reg,v);
}

static int ring_alloc(struct ath10k_ce*c,struct ath10k_ce_ring*r,unsigned count,unsigned size){
	if(count<2||(count&(count-1))||count>2048||!size||size>65535)return EINVAL;
	r->count=count,r->size=size;
	if(!(r->slots=zalloc(count*sizeof(*r->slots))))return ENOMEM;
	if(!(r->desc=dma_alloc_coherent(c->dev,count*sizeof(*r->desc),&r->dma)))return ENOMEM;
	if((r->dma&7)||r->dma>CE_MASK||count*sizeof(*r->desc)-1>CE_MASK-r->dma)return ERANGE;
	memset(r->desc,0,count*sizeof(*r->desc));
	for(unsigned i=0;i<count;i++){
		struct ath10k_ce_slot*s=&r->slots[i];
		if(!(s->data=dma_alloc_coherent(c->dev,size,&s->dma)))return ENOMEM;
		if(s->dma>CE_MASK||size-1>CE_MASK-s->dma)return ERANGE;
	}
	return 0;
}

static int ring_free(struct ath10k_ce*c,struct ath10k_ce_ring*r){
	int error=0,n;
	if(r->slots)for(unsigned i=0;i<r->count;i++){
		struct ath10k_ce_slot*s=&r->slots[i];
		if(!s->data)continue;
		n=dma_free_coherent_checked(c->dev,r->size,s->data,s->dma);
		if(n){if(!error)error=n;continue;}
		*s=(struct ath10k_ce_slot){0};
	}
	if(error)return error;
	if(r->desc){
		if((error=dma_free_coherent_checked(c->dev,r->count*sizeof(*r->desc),r->desc,r->dma)))return error;
		r->desc=NULL;
	}
	free(r->slots);
	*r=(struct ath10k_ce_ring){0};
	return 0;
}

int ath10k_ce_free(struct ath10k_ce*c,bool stopped){
	int r,error=0;
	if(!c||!c->dev)return EINVAL;
	if(c->published&&!stopped)return EBUSY;
	for(unsigned i=0;i<ATH10K_CE_COUNT;i++){
		if((r=ring_free(c,&c->pipe[i].tx))&&!error)error=r;
		if((r=ring_free(c,&c->pipe[i].rx))&&!error)error=r;
	}
	if(!error)c->published=c->started=false;
	return error?:dma_cleanup_failed_coherent(c->dev);
}

int ath10k_ce_alloc(struct ath10k_ce*c){
	static const struct{unsigned tx,rx,size;}cfg[ATH10K_CE_COUNT]={
		{16,0,2048},{0,64,2048},{0,64,2048},{32,0,2048},
		{256,0,256},{0,64,512},{0,0,0},{0,0,0},
		{0,0,0},{0,64,2048},{0,64,2048},{0,64,2048},
	};
	int r;
	if(!c||!c->dev||!c->read||!c->write||c->published)return EINVAL;
	spinlock_init(&c->lock);
	for(unsigned i=0;i<ATH10K_CE_COUNT;i++){
		if(c->pipe[i].tx.count||c->pipe[i].rx.count)return EBUSY;
	}
	for(unsigned i=0;i<ATH10K_CE_COUNT;i++){
		if(cfg[i].tx&&(r=ring_alloc(c,&c->pipe[i].tx,cfg[i].tx,cfg[i].size)))return r;
		if(cfg[i].rx&&(r=ring_alloc(c,&c->pipe[i].rx,cfg[i].rx,cfg[i].size)))return r;
	}
	return 0;
}

int ath10k_ce_interrupts(struct ath10k_ce*c,bool enable){
	int r;
	if(!c||!c->write)return EINVAL;
	for(unsigned i=0;i<ATH10K_CE_COUNT;i++){
		bool used=c->pipe[i].tx.count||c->pipe[i].rx.count;
		if((r=wr(c,i,0x2c,enable&&used&&i!=4?1:0)))return r;
	}
	return 0;
}

static int ring_start(struct ath10k_ce*c,unsigned p,struct ath10k_ce_ring*r,bool rx){
	unsigned base=rx?0xc:0,index=rx?0x48:0x44,write=rx?0x40:0x3c;
	uint32_t v,w;
	int n;
	if(!r->count)return 0;
	if((n=rd(c,p,index,&v))||(n=rd(c,p,write,&w)))return n;
	if(v>=r->count||w>=r->count||v!=w)return EBUSY;
	r->read=v,r->write=w;
	if((n=wr(c,p,base,r->dma))||(n=wr(c,p,base+4,(r->dma>>32)&31))||
		(n=wr(c,p,base+8,r->count))||(n=wr(c,p,rx?0x50:0x4c,r->count)))return n;
	if(rx){
		for(unsigned i=0;i<r->count-1;i++){
			r->desc[r->write]=(struct ath10k_ce_desc){.address=htole64(r->slots[r->write].dma)};
			r->write=(r->write+1)&(r->count-1);
		}
		__sync_synchronize();
		if((n=wr(c,p,write,r->write)))return n;
	}
	return 0;
}

int ath10k_ce_start(struct ath10k_ce*c){
	int r;
	if(!c||c->published)return EINVAL;
	c->published=true;
	if((r=ath10k_ce_interrupts(c,false)))return r;
	for(unsigned p=0;p<ATH10K_CE_COUNT;p++){
		if((r=wr(c,p,0x34,0))||(r=wr(c,p,0x30,31))||(r=wr(c,p,0x38,0x3e0)))return r;
		struct ath10k_ce_pipe*pipe=&c->pipe[p];
		if(!pipe->tx.count&&!pipe->rx.count)continue;
		uint32_t ctrl;
		if((r=rd(c,p,0x18,&ctrl)))return r;
		ctrl=(ctrl&~(0xffffU|BIT(17)|BIT(18)|BIT(19)))|(pipe->tx.size?:2048);
		if((r=wr(c,p,0x18,ctrl)))return r;
		if((r=ring_start(c,p,&pipe->tx,false))||(r=ring_start(c,p,&pipe->rx,true)))return r;
	}
	c->started=true;
	return ath10k_ce_interrupts(c,true);
}

int ath10k_ce_send(struct ath10k_ce*c,unsigned pipe,const void*data,size_t len,unsigned id){
	int ret=0;
	if(!c||pipe>=ATH10K_CE_COUNT||!data||!len||id>0xfff)return EINVAL;
	struct ath10k_ce_ring*r=&c->pipe[pipe].tx;
	uintn_t flags=spinlock_lock_irqsave(&c->lock);
	if(!c->started){ret=ENETDOWN;goto out;}
	if(!r->count||len>r->size){ret=EMSGSIZE;goto out;}
	unsigned next=(r->write+1)&(r->count-1);
	if(next==r->read){ret=EAGAIN;goto out;}
	memcpy(r->slots[r->write].data,data,len);
	r->desc[r->write]=(struct ath10k_ce_desc){.address=htole64(r->slots[r->write].dma),
		.length=htole16(len),.flags=htole16(id<<4)};
	__sync_synchronize();
	ret=wr(c,pipe,0x3c,next);
	if(!ret)r->write=next;
out:
	spinlock_unlock_irqrestore(&c->lock,flags);
	return ret;
}

int ath10k_ce_poll(struct ath10k_ce*c){
	int n;
	if(!c||!c->started)return ENETDOWN;
	for(unsigned p=0;p<ATH10K_CE_COUNT;p++){
		uint32_t status,hw;
		if((n=rd(c,p,0x38,&status)))return n;
		if(status&0x3e0)return EIO;
		if((n=wr(c,p,0x30,31)))return n;
		struct ath10k_ce_ring*r=&c->pipe[p].tx;
		if(r->count){
			if((n=rd(c,p,0x44,&hw)))return n;
			if(hw>=r->count)return EBADMSG;
			for(unsigned budget=0;budget<r->count;budget++){
				uintn_t flags=spinlock_lock_irqsave(&c->lock);
				if(r->read==hw){spinlock_unlock_irqrestore(&c->lock,flags);break;}
				if(r->read==r->write){spinlock_unlock_irqrestore(&c->lock,flags);return EBADMSG;}
				__sync_synchronize();
				unsigned id=le16toh(r->desc[r->read].flags)>>4;
				r->read=(r->read+1)&(r->count-1);
				spinlock_unlock_irqrestore(&c->lock,flags);
				if(c->transmitted)c->transmitted(c->priv,p,id);
			}
		}
		r=&c->pipe[p].rx;
		if(!r->count)continue;
		if((n=rd(c,p,0x48,&hw)))return n;
		if(hw>=r->count)return EBADMSG;
		for(unsigned budget=0;r->read!=hw&&budget<r->count;budget++){
			__sync_synchronize();
			unsigned length=le16toh(r->desc[r->read].length);
			if(!length)break;
			if(length>r->size)return EMSGSIZE;
			if(c->receive)c->receive(c->priv,p,r->slots[r->read].data,length);
			r->desc[r->read].length=0;
			r->read=(r->read+1)&(r->count-1);
			r->desc[r->write]=(struct ath10k_ce_desc){.address=htole64(r->slots[r->write].dma)};
			r->write=(r->write+1)&(r->count-1);
			__sync_synchronize();
			if((n=wr(c,p,0x40,r->write)))return n;
		}
	}
	return 0;
}
