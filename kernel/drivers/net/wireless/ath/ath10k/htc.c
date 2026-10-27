/* SPDX-License-Identifier: ISC */
/* Copyright (c) 2005-2011 Atheros Communications Inc.
 * Copyright (c) 2011-2017 Qualcomm Atheros, Inc.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"htc.h"

static const uint16_t services[]={0x100,0x300};

void ath10k_htc_init(struct ath10k_htc*h,struct ath10k_ce*ce,uint64_t now){
	*h=(struct ath10k_htc){.ce=ce,.deadline=now+10000};
	spinlock_init(&h->lock);
	h->endpoint[0]=(struct ath10k_endpoint){.service=1,.pipe=0,.max_size=256};
}

static int send_locked(struct ath10k_htc*h,unsigned endpoint,const void*data,size_t len,unsigned id){
	struct ath10k_endpoint*ep=&h->endpoint[endpoint];
	uint8_t*packet;
	unsigned credits=ep->flow?(len+8+h->ready.credit_size-1)/h->ready.credit_size:0;
	int r;
	if(len>ep->max_size)return EMSGSIZE;
	if(credits>ep->credits)return EAGAIN;
	if(!(packet=malloc(8+len)))return ENOMEM;
	r=ath_htc_header(packet,8,endpoint,len,ep->flow?1:0,ep->sequence);
	if(!r){
		memcpy(packet+8,data,len);
		r=ath10k_ce_send(h->ce,ep->pipe,packet,len+8,id);
	}
	if(!r)ep->credits-=credits,ep->sequence++;
	free(packet);
	return r;
}

int ath10k_htc_send(struct ath10k_htc*h,unsigned service,const void*data,size_t len,unsigned id){
	int r=ENOTCONN;
	if(!h||!data||!len)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	if(h->error){r=h->error;goto out;}
	for(unsigned i=0;i<ATH_HTC_ENDPOINTS;i++)if(h->endpoint[i].service==service){
		r=send_locked(h,i,data,len,id);
		break;
	}
out:
	spinlock_unlock_irqrestore(&h->lock,flags);
	return r;
}

void ath10k_htc_receive(struct ath10k_htc*h,const void*data,size_t len){
	struct ath_htc_frame frame;
	unsigned service=0;
	int r=ath_htc_decode(data,len,&frame);
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	if(h->error)goto out;
	if(r){h->error=r;goto out;}
	/* SETUP_COMPLETE disables bundles; CE may still align a frame to 4 bytes. */
	if(len-frame.consumed>3){h->error=EBADMSG;goto out;}
	for(unsigned i=1;i<ATH_HTC_ENDPOINTS;i++){
		struct ath10k_endpoint*ep=&h->endpoint[i];
		if(frame.credits[i]&&(!ep->service||frame.credits[i]>h->ready.credits-ep->credits)){
			h->error=EBADMSG;goto out;
		}
	}
	for(unsigned i=1;i<ATH_HTC_ENDPOINTS;i++)h->endpoint[i].credits+=frame.credits[i];
	if(frame.endpoint){
		service=h->endpoint[frame.endpoint].service;
		if(!service)h->error=EPROTO;
		goto out;
	}
	if(!frame.size)goto out;
	if(h->state==ATH10K_HTC_WAIT){
		if((r=ath_htc_ready_parse(frame.data,frame.size,&h->ready))){h->error=r;goto out;}
		h->state=ATH10K_HTC_CONNECT;
	}else if(h->state==ATH10K_HTC_RESPONSE){
		struct ath_htc_service reply;
		if((r=ath_htc_service_parse(frame.data,frame.size,&reply))){h->error=r;goto out;}
		if(reply.id!=services[h->service_index]||reply.endpoint>=h->ready.endpoints||
			h->endpoint[reply.endpoint].service){h->error=EPROTO;goto out;}
		h->endpoint[reply.endpoint]=(struct ath10k_endpoint){.service=reply.id,.max_size=reply.max_size,
			.pipe=reply.id==0x100?3:4,.credits=reply.id==0x100?h->ready.credits:0,.flow=reply.id==0x100};
		h->service_index++;
		h->state=h->service_index==ARRAY_SIZE(services)?ATH10K_HTC_SETUP:ATH10K_HTC_CONNECT;
	}else h->error=EPROTO;
out:
	spinlock_unlock_irqrestore(&h->lock,flags);
	if(!h->error&&service&&frame.size&&h->receive)h->receive(h->priv,service,frame.data,frame.size);
}

int ath10k_htc_poll(struct ath10k_htc*h,uint64_t now){
	int r=EAGAIN;
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	if(h->error){r=h->error;goto out;}
	if(h->state==ATH10K_HTC_RUNNING){r=0;goto out;}
	if(now>=h->deadline){r=h->error=ETIMEDOUT;goto out;}
	if(h->state==ATH10K_HTC_CONNECT){
		uint8_t msg[8];
		unsigned allocation=h->service_index?8:MIN(h->ready.credits,255U)<<8;
		if(!h->service_index&&h->ready.credits>255){r=h->error=ENOTSUP;goto out;}
		ath_htc_connect(msg,sizeof(msg),services[h->service_index],allocation);
		r=send_locked(h,0,msg,sizeof(msg),0);
		if(!r)h->state=ATH10K_HTC_RESPONSE,h->deadline=now+10000;
	}else if(h->state==ATH10K_HTC_SETUP){
		uint8_t msg[12]={5};
		r=send_locked(h,0,msg,sizeof(msg),0);
		if(!r)h->state=ATH10K_HTC_RUNNING;
	}
	if(!r)r=h->state==ATH10K_HTC_RUNNING?0:EAGAIN;
	else if(r!=EAGAIN)h->error=r;
out:
	spinlock_unlock_irqrestore(&h->lock,flags);
	return r;
}
