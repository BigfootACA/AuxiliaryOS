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
	if((service==ATH12K_HTC_WMI||service==ATH12K_HTC_HTT)&&t->command_traces<96){
		t->command_traces++;
		dev_debug(t->ar->mhi.cntrl_dev,"ath12k command TX: service %x id %x length %zu sequence %u",
			service,length>=4?get32(data)&(service==ATH12K_HTC_WMI?0xffffffU:255U):0,length,ep->sequence);
	}
	r=ath12k_ce_send(t,ep->pipe,endpoint,header,data,length);
	if(!r){
		ep->sequence++;ep->credits-=credits;
		if(service==ATH12K_HTC_WMI&&length>=20&&(get32(data)&0xffffff)==ATH12K_WMI_VDEV_PARAM)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k vdev parameter sent: vdev %u parameter %#x value %#x",get32(data+8),get32(data+12),get32(data+16));
		if(service==ATH12K_HTC_WMI&&length>=28&&(get32(data)&0xffffff)==ATH12K_WMI_PEER_PARAM)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k peer parameter sent: vdev %u parameter %#x value %#x",get32(data+8),get32(data+20),get32(data+24));
		if(service==ATH12K_HTC_HTT&&length==68&&(get32(data)&255)==12)
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k RX filter sent: identity %#x flags0/1/2/3 %#x/%#x/%#x/%#x TLVs %#x",get32(data),get32(data+8),get32(data+12),get32(data+16),get32(data+20),get32(data+24));
		if(t->htc_sent++<32){
			dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTC TX: ep %u service 0x%x length %zu credits %u -> %u header %08x/%08x id %08x",
				endpoint,service,length,ep->credits+credits,ep->credits,
				le32toh(header[0]),le32toh(header[1]),length>=4?get32(data):0);
			if(service==ATH12K_HTC_WMI&&length==332&&get32(data)==1)
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI INIT flags2 %08x host services %08x",
					get32(data+308),get32(data+312));
			if(service==ATH12K_HTC_HTT&&(length==52||length==68)){
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTT words 0-7: %08x %08x %08x %08x %08x %08x %08x %08x",
					get32(data),get32(data+4),get32(data+8),get32(data+12),
					get32(data+16),get32(data+20),get32(data+24),get32(data+28));
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTT words 8-12: %08x %08x %08x %08x %08x",
					get32(data+32),get32(data+36),get32(data+40),get32(data+44),get32(data+48));
				if(length==68)dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTT words 13-16: %08x %08x %08x %08x",
					get32(data+52),get32(data+56),get32(data+60),get32(data+64));
			}
		}
	}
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
				if(t->htc_received<32)
					dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTC credit: endpoint %u +%u = %u",
						endpoint,credits,ep->credits);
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
		dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTC service 0x%04x connected: endpoint %u, pipe %u",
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
	if(!t)return EBADMSG;
	if(!data||length<8){t->htc_short++;return EBADMSG;}
	header=get32(packet),endpoint=header&255,flags=(header>>8)&255,bytes=header>>16;
	if(t->diagnostic&&t->raw_htc<64){
		t->raw_htc++;
		uint32_t words[3]={0};
		unsigned available=MIN((size_t)bytes,length-8);
		memcpy(words,packet+8,MIN(sizeof(words),(size_t)available));
		dev_debug(pci_dma_device(t->ar->pdev),"ath12k raw HTC: length %zu header %08x/%08x ep %u service %x payload %08x/%08x/%08x waiting %x",
			length,header,get32(packet+4),endpoint,
			endpoint<ATH12K_HTC_MAX_EP?t->endpoint[endpoint].service:0,
			le32toh(words[0]),le32toh(words[1]),le32toh(words[2]),t->probe_cookie);
		unsigned n=flags&2?get32(packet+4)&255:0;
		if(bytes<=length-8&&n<=bytes&&n){
			char hex[33];
			const uint8_t*raw=packet+8+bytes-n;
			for(unsigned i=0;i<MIN(n,16U);i++){
				hex[i*2]="0123456789abcdef"[raw[i]>>4];
				hex[i*2+1]="0123456789abcdef"[raw[i]&15];
			}
			hex[MIN(n,16U)*2]=0;
			dev_debug(pci_dma_device(t->ar->pdev),"ath12k raw HTC trailer: %u bytes first16 %s",n,hex);
		}
	}
	if(endpoint>=ATH12K_HTC_MAX_EP||!t->endpoint[endpoint].connected||bytes>length-8){t->htc_invalid++;return EBADMSG;}
	t->endpoint_received[endpoint]++;
	if(flags&0xf0){t->htc_invalid++;return ENOTSUP;}
	payload=packet+8;
	if(flags&2){
		trail=get32(packet+4)&255;
		if(trail>bytes)return EBADMSG;
		if((r=trailer(t,payload+bytes-trail,trail)))return r;
	}
	bytes-=trail;
	if(t->htc_received++<32)
		dev_debug(pci_dma_device(t->ar->pdev),"ath12k HTC RX: endpoint %u flags 0x%x payload %u trailer %u id 0x%x",
			endpoint,flags,bytes,trail,bytes>=4?get32(payload):0);
	if(!bytes)return 0;
	if(!endpoint)return control(t,payload,bytes);
	if(t->endpoint[endpoint].service==ATH12K_HTC_HTT){
		if(bytes<4){t->htc_short++;return EBADMSG;}
		unsigned type=get32(payload)&255;
		struct ath12k_t2h_count*c=&t->t2h[type];
		uint64_t now=timer_read_milliseconds();
		if(!c->received)c->first=now,c->min_length=bytes;
		c->received++,c->last=now,c->min_length=MIN(c->min_length,bytes),c->max_length=MAX(c->max_length,bytes);
		if(!t->dp)return EPROTO;
		if((r=ath12k_htt_event(t->dp,payload,bytes))){c->errors++;return r;}
		if(!type){c->handled++;return 0;}
		struct ath12k_peer_map peer;
		r=ath12k_htt_peer_event(payload,bytes,&peer);
		if(r!=ENOENT){
			if(r){c->errors++;return r;}
			c->handled++;
			if(t->peer_active){
				if(peer.mapped&&peer.vdev==t->peer.vdev&&!memcmp(peer.address,t->peer.address,6))t->peer=peer;
				else if(!peer.mapped&&t->peer.mapped&&peer.id==t->peer.id)t->peer.mapped=false;
			}
			return 0;
		}
		if(t->diagnostic&&t->sring.pending&&bytes>=12&&(get32(payload)&255)==0x1c){
			r=ath12k_htt_sring_event(&t->sring,payload,bytes,ath12k_sring_received,t);
			if(r!=ENOENT){
				c->handled++;
				if(r)t->sring.pending=false,t->sring_result=r;
				else if(t->sring.done)t->sring_result=t->sring.status?EREMOTEIO:0;
				dev_debug(t->ar->mhi.cntrl_dev,"ath12k SRING response: cookie %llx status %u done %u messages %u records %u matched %u result %d",
					(unsigned long long)t->sring.cookie,t->sring.status,t->sring.done,t->sring.messages,
					t->sring.records,t->sring_logged,t->sring_result);
				return 0;
			}
		}
		if(ath12k_census_htt(t,payload,bytes)){c->handled++;return 0;}
		if(!c->unhandled){
			c->unhandled=true;
			/* As mainline: firmware sends HTT types this driver does not consume. */
			dev_debug(t->ar->mhi.cntrl_dev,"ath12k unhandled T2H: endpoint %u service %#x type %#x bytes %u uptime %llu",endpoint,ATH12K_HTC_HTT,type,bytes,(unsigned long long)now);
		}
	}
	if(t->endpoint[endpoint].service==ATH12K_HTC_WMI){
		bool extended=t->wmi.extended,extended2=t->wmi.extended2,ready=t->wmi.ready;
		if((r=ath12k_wmi_event(&t->wmi,payload,bytes))){
			dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI event 0x%x (%u bytes): %s; RF %u scan %u MACs %u memory %u",
				bytes>=4?get32(payload)&0xffffff:0,bytes,strerror(r),t->wmi.service.rf_chains,
				t->wmi.service.max_scan,t->wmi.service.max_macs,t->wmi.service.mem_requests);
			if(t->wmi.num_modes<ARRAY_SIZE(t->wmi.modes)){
				const struct ath12k_wmi_mode*mode=&t->wmi.modes[t->wmi.num_modes];
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI next mode: id %u PHY map 0x%x config 0x%x",
					mode->id,mode->phys,mode->config);
			}
			if(t->wmi.num_mac<ARRAY_SIZE(t->wmi.mac)){
				const struct ath12k_wmi_mac_phy*mac=&t->wmi.mac[t->wmi.num_mac];
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI caps: %u modes, %u MACs, %u PHYs; next MAC mode %u pdev %u PHY %u bands 0x%x",
					t->wmi.num_modes,t->wmi.num_mac,t->wmi.num_phys,mac->mode,mac->pdev,mac->phy,mac->bands);
			}
			return r;
		}
		if(t->wmi.extended&&!extended)
			dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI extended capabilities: %u modes, %u MAC/PHY records, %u PHYs",
				t->wmi.num_modes,t->wmi.num_mac,t->wmi.num_phys);
		if(t->wmi.extended2&&!extended2)
			dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI extended2 capabilities: regulatory DB 0x%x, flags 0x%x",
				t->wmi.reg_db,t->wmi.target_flags);
		if(t->wmi.ready&&!ready)
			dev_info(pci_dma_device(t->ar->pdev),"ath12k WMI ready: %02x:%02x:%02x:%02x:%02x:%02x",
				t->wmi.address[0],t->wmi.address[1],t->wmi.address[2],
				t->wmi.address[3],t->wmi.address[4],t->wmi.address[5]);
		if(ath12k_census_wmi(t,payload,bytes))return 0;
		if((get32(payload)&0xffffff)==ATH12K_WMI_DIAGNOSTIC)return 0;
		bool handled;
		if((r=ath12k_control_event(t,payload,bytes,&handled)))return r;
		if(handled)return 0;
	}
	if(t->queued>=ATH12K_EVENT_LIMIT){
		if(t->endpoint[endpoint].service==ATH12K_HTC_HTT&&bytes>=4)t->t2h[get32(payload)&255].discarded++;
		if(!t->dropped)
			dev_warn(pci_dma_device(t->ar->pdev),"ath12k event queue overrun: service 0x%x event 0x%x",
				t->endpoint[endpoint].service,bytes>=4?get32(payload):0);
		if(t->dropped<UINT32_MAX)t->dropped++;
		t->overflow=true;
		return 0;
	}
	skb=alloc_skb(bytes,0);
	if(!skb)return ENOMEM;
	skb_put_data(skb,payload,bytes);
	ATH12K_TRANSPORT_CB(skb)->service=t->endpoint[endpoint].service;
	skb_queue_tail(&t->receive,skb),t->queued++;
	if(t->wmi.service_seen&&!t->service_seen){
		t->service_seen=true;
		dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI service-ready event received (%u bytes)",bytes);
		dev_debug(pci_dma_device(t->ar->pdev),"ath12k WMI firmware 0x%x: %u RF chains, %u MACs, %u scan channels",
			t->wmi.service.version,t->wmi.service.rf_chains,t->wmi.service.max_macs,t->wmi.service.max_scan);
	}
	return 0;
}
