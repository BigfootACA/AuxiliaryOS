/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2013-2014, 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include"transport-internal.h"

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

int ath12k_service_pipe(const struct ath12k_ce_config*config,unsigned service,
	unsigned direction,unsigned*pipe){
	if(!config||!service||!pipe||(direction!=1&&direction!=2))return EINVAL;
	for(unsigned i=0;i<config->num_services;i++){
		const struct ath12k_ce_service*s=&config->services[i];
		if(s->service==service&&s->direction==direction){
			if(s->pipe>=config->num_host)return ERANGE;
			*pipe=s->pipe;
			return 0;
		}
	}
	return ENOENT;
}

int ath12k_htc_send(struct ath12k_transport*t,unsigned service,const void*data,size_t length){
	struct ath12k_htc_endpoint*ep=NULL;
	uint32_t header[2];
	unsigned endpoint,credits=0;
	int r;
	if(!t||!data||!length)return EINVAL;
	for(endpoint=0;endpoint<ATH12K_HTC_MAX_EP;endpoint++)
		if(t->endpoint[endpoint].connected&&t->endpoint[endpoint].service==service){
			ep=&t->endpoint[endpoint];
			break;
		}
	if(!ep)return ENOTCONN;
	if(length>ep->max_tx||length>UINT16_MAX)return EMSGSIZE;
	if(ep->flow){
		if(!t->credit_size)return EPROTO;
		credits=(length+8+t->credit_size-1)/t->credit_size;
		if(credits>ep->limit)return EMSGSIZE;
		if(credits>ep->credits)return EAGAIN;
	}
	header[0]=htole32(endpoint|(ep->flow?BIT(8):0)|((uint32_t)length<<16));
	header[1]=htole32((uint32_t)ep->sequence<<8);
	r=ath12k_ce_send(t,ep->pipe,endpoint,header,data,length);
	if(!r){ep->sequence++;ep->credits-=credits;}
	return r;
}

static int trailer(struct ath12k_transport*t,const uint8_t*data,size_t length){
	while(length){
		unsigned id,n;
		if(length<4)return EBADMSG;
		id=data[0],n=data[1];
		data+=4,length-=4;
		if(n>length)return EBADMSG;
		if(id==1){
			if(n%4)return EBADMSG;
			for(unsigned i=0;i<n;i+=4){
				unsigned endpoint=data[i],credits=data[i+1];
				if(endpoint>=ATH12K_HTC_MAX_EP)return EBADMSG;
				struct ath12k_htc_endpoint*ep=&t->endpoint[endpoint];
				if(!ep->connected||!ep->flow)continue;
				if(ep->credits>ep->limit||credits>ep->limit-ep->credits)return EBADMSG;
				ep->credits+=credits;
			}
		}
		data+=n,length-=n;
	}
	return 0;
}

static int control(struct ath12k_transport*t,const uint8_t*data,size_t length){
	uint32_t first,second;
	unsigned id;
	if(length<4)return EBADMSG;
	first=get32(data),id=first&0xffff;
	if(id==1){
		if(length<8||t->htc_ready)return EBADMSG;
		second=get32(data+4);
		t->credits=first>>16,t->credit_size=second&0xffff,t->max_endpoints=(second>>16)&255;
		if(!t->credits||!t->credit_size||t->max_endpoints<3||t->max_endpoints>ATH12K_HTC_MAX_EP)
			return ENOTSUP;
		if(length>=12&&(get32(data+8)&255)>1)return ENOTSUP;
		t->htc_ready=true;
		dev_info(pci_dma_device(t->ar->pdev),"ath12k HTC ready: %u credits, %u bytes, %u endpoints",
			t->credits,t->credit_size,t->max_endpoints);
	}else if(id==3){
		unsigned service=first>>16,endpoint,max_tx,pipe;
		int r;
		if(length<12||!t->htc_ready||service!=t->waiting)return EBADMSG;
		second=get32(data+4);
		if(second&255)return EREMOTEIO;
		endpoint=(second>>8)&255,max_tx=second>>16;
		if(!endpoint||endpoint>=t->max_endpoints||!max_tx||t->endpoint[endpoint].connected)
			return EBADMSG;
		if((get32(data+8)&255)>length-12)return EBADMSG;
		if((r=ath12k_service_pipe(t->config,service,2,&pipe)))return r;
		struct ath12k_htc_endpoint*ep=&t->endpoint[endpoint];
		unsigned limit=service==ATH12K_HTC_WMI?MIN(t->credits,255U):0;
		if(t->config->host[pipe].bytes<8)return EINVAL;
		*ep=(struct ath12k_htc_endpoint){.connected=true,.service=service,.pipe=pipe,
			.max_tx=MIN(max_tx,t->config->host[pipe].bytes-8),.flow=limit!=0,.limit=limit,.credits=limit};
		t->waiting=0;
		dev_info(pci_dma_device(t->ar->pdev),"ath12k HTC service 0x%04x connected: endpoint %u, pipe %u",
			service,endpoint,pipe);
	}
	return 0;
}

int ath12k_htc_receive(struct ath12k_transport*t,const void*data,size_t length){
	const uint8_t*packet=data,*payload;
	struct sk_buff*skb;
	uint32_t header;
	unsigned endpoint,flags,bytes,trail=0;
	int r;
	if(!t||!data||length<8)return EBADMSG;
	header=get32(packet),endpoint=header&255,flags=(header>>8)&255,bytes=header>>16;
	if(endpoint>=ATH12K_HTC_MAX_EP||!t->endpoint[endpoint].connected||bytes>length-8)return EBADMSG;
	if(flags&0xf0)return ENOTSUP;
	payload=packet+8;
	if(flags&2){
		trail=get32(packet+4)&255;
		if(trail>bytes)return EBADMSG;
		if((r=trailer(t,payload+bytes-trail,trail)))return r;
	}
	bytes-=trail;
	if(!bytes)return 0;
	if(!endpoint)return control(t,payload,bytes);
	bool service_ready=t->endpoint[endpoint].service==ATH12K_HTC_WMI&&bytes>=4&&
		(get32(payload)&0xffffff)==1;
	if(service_ready&&(bytes<8||(get32(payload+4)&0xffff)>bytes-8))return EBADMSG;
	if(t->queued>=32)return ENOSPC;
	skb=alloc_skb(bytes,0);
	if(!skb)return ENOMEM;
	skb_put_data(skb,payload,bytes);
	ATH12K_TRANSPORT_CB(skb)->service=t->endpoint[endpoint].service;
	skb_queue_tail(&t->receive,skb),t->queued++;
	if(service_ready&&!t->service_seen){
		t->service_seen=true;
		dev_info(pci_dma_device(t->ar->pdev),"ath12k WMI service-ready event received (%u bytes)",bytes);
	}
	return 0;
}
