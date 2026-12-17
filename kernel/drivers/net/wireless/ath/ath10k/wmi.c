/* SPDX-License-Identifier: ISC */
/* Copyright (c) 2005-2011 Atheros Communications Inc.
 * Copyright (c) 2011-2017 Qualcomm Atheros, Inc.
 * Copyright (c) 2018-2019 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<errno.h>
#include<endian.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/net/ethernet.h>
#include"wmi.h"

struct resource_config{
	uint32_t vdevs,peers,offload_peers,reorder,peer_keys,tids,ast,tx_chain,rx_chain,rx_timeout[4];
	uint32_t decap,scan,bmiss,roam,roam_profiles,mcast_groups,mcast_entries,mcast_mode;
	uint32_t dbg,wds,burst,delim,skip_defrag,vow,gtk,msdu,frags,tdls_vdevs,tdls_entries;
	uint32_t beacon,filters,wow,keepalive,pattern_size,sleep_sta,buffer_sta,separate;
	uint32_t ocb_vdevs,ocb_channels,ocb_schedules,capability;
};

void ath10k_wmi_init(struct ath10k_wmi*w,struct ath10k_htc*h,uint64_t now){
	*w=(struct ath10k_wmi){.htc=h,.deadline=now+10000};
	skb_queue_head_init(&w->tx);
}

int ath10k_wmi_free(struct ath10k_wmi*w,bool stopped){
	int r;
	if(!w||!w->htc)return EINVAL;
	for(unsigned i=0;i<ATH10K_WMI_MEM_MAX;i++)if(w->mem[i].data&&!stopped)return EBUSY;
	skb_queue_purge(&w->tx);
	for(unsigned i=0;i<ATH10K_WMI_MEM_MAX;i++){
		struct ath10k_wmi_memory*m=&w->mem[i];
		if(!m->data)continue;
		if((r=dma_free_coherent_checked(w->htc->ce->dev,m->size,m->data,m->dma)))return r;
		*m=(struct ath10k_wmi_memory){0};
	}
	return 0;
}

int ath10k_wmi_command(struct ath10k_wmi*w,unsigned id,const void*data,size_t len){
	struct sk_buff*skb;
	uint32_t cmd=htole32(id);
	if(!w||!id||id>0xffffff||len>2000||(!data&&len))return EINVAL;
	if(w->error)return w->error;
	if(!(skb=alloc_skb(len+4,GFP_KERNEL)))return ENOMEM;
	memcpy(skb_put(skb,4),&cmd,4);
	if(len)memcpy(skb_put(skb,len),data,len);
	uintn_t flags=spinlock_lock_irqsave(&w->tx.lock);
	if(w->tx.qlen>=64){spinlock_unlock_irqrestore(&w->tx.lock,flags);kfree_skb(skb);return EAGAIN;}
	__skb_queue_tail(&w->tx,skb);
	spinlock_unlock_irqrestore(&w->tx.lock,flags);
	return 0;
}

static int service_ready(struct ath10k_wmi*w,const uint8_t*data,size_t len){
	struct ath_tlv_iter iter={data,len};
	struct ath_tlv tlv;
	bool service=false,bitmap=false,requests=false,regulatory=false;
	int r;
	if(w->state!=ATH10K_WMI_SERVICE)return EPROTO;
	while(!(r=ath_tlv_next(&iter,&tlv))){
		if(tlv.tag==32){
			if(service||tlv.size<sizeof(w->service))return EBADMSG;
			memcpy(&w->service,tlv.data,sizeof(w->service));
			service=true;
		}else if(tlv.tag==33){
			if(regulatory||tlv.size<sizeof(w->regulatory))return EBADMSG;
			memcpy(w->regulatory,tlv.data,sizeof(w->regulatory));
			regulatory=true;
		}else if(tlv.tag==16){
			if(tlv.size&3)return EBADMSG;
			if(!bitmap){
				if(!tlv.size)return EBADMSG;
				uint32_t bits;
				if(tlv.size>76){
					memcpy(&bits,tlv.data+(65/4)*4,4),w->full_reorder=(le32toh(bits)&BIT(65%4))!=0;
					memcpy(&bits,tlv.data+(76/4)*4,4),w->management_wmi=(le32toh(bits)&BIT(76%4))!=0;
				}
				bitmap=true;
			}
		}else if(tlv.tag==18){
			requests=true;
			struct ath_tlv_iter sub={tlv.data,tlv.size};
			struct ath_tlv entry;
			while(!(r=ath_tlv_next(&sub,&entry))){
				if(entry.tag!=34)continue;
				if(entry.size!=sizeof(struct ath10k_wmi_mem_req)||w->n_request==ATH10K_WMI_MEM_MAX)return EBADMSG;
				memcpy(&w->request[w->n_request++],entry.data,entry.size);
			}
			if(r!=ENOENT)return r;
		}
	}
	if(r!=ENOENT)return r;
	if(!service||!regulatory||!bitmap||!requests||le32toh(w->service.n_mem)!=w->n_request)return EBADMSG;
	if(!w->full_reorder||!w->management_wmi)return ENOTSUP;
	if(le32toh(w->service.abi[0])!=0x1000000||le32toh(w->service.abi[2])!=0x5f414351||
		le32toh(w->service.abi[3])!=0x4c4d||w->service.abi[4]||w->service.abi[5])return ENOTSUP;
	if(!le32toh(w->service.chains)||le32toh(w->service.chains)>3)return ENOTSUP;
	w->state=ATH10K_WMI_ALLOCATE;
	dev_debug(w->htc->ce->dev,"ath10k WMI SERVICE_READY ABI %u, %u host memory requests",
		le32toh(w->service.abi[1]),w->n_request);
	return 0;
}

void ath10k_wmi_receive(struct ath10k_wmi*w,const void*data,size_t len){
	uint32_t id;
	int r=0;
	if(w->error)return;
	if(len<4){w->error=EBADMSG;return;}
	memcpy(&id,data,4),id=le32toh(id)&0xffffff;
	data=(const uint8_t*)data+4,len-=4;
	if(id==1)r=service_ready(w,data,len);
	else if(id==2){
		struct ath_tlv_iter iter={data,len};
		struct ath_tlv tlv;
		bool found=false;
		if(w->state!=ATH10K_WMI_WAIT){w->error=EPROTO;return;}
		while(!(r=ath_tlv_next(&iter,&tlv)))if(tlv.tag==35){
			if(found||tlv.size<36){r=EBADMSG;break;}
			uint32_t status;
			memcpy(&status,tlv.data+32,4);
			if(status){r=EREMOTEIO;break;}
			memcpy(w->address,tlv.data+24,6);
			if((w->address[0]&1)||!memcmp(w->address,"\0\0\0\0\0\0",6)){
				ethernet_random_address(w->address);
				dev_debug(w->htc->ce->dev,"ath10k WMI READY had invalid MAC; generated %02x:%02x:%02x:%02x:%02x:%02x",
					w->address[0],w->address[1],w->address[2],
					w->address[3],w->address[4],w->address[5]);
			}
			found=true;
		}
		if(r==ENOENT)r=found?0:EBADMSG;
		if(!r){w->state=ATH10K_WMI_READY;dev_info(w->htc->ce->dev,"ath10k WMI READY");}
	}else if(w->event)w->event(w->priv,id,data,len);
	if(r){
		dev_debug(w->htc->ce->dev,"ath10k WMI rx id=%#x len=%zu state=%u err=%d",
			id,len,w->state,r);
		w->error=r;
	}
}

static int allocate_memory(struct ath10k_wmi*w){
	size_t total=0;
	for(unsigned i=0;i<w->n_request;i++){
		struct ath10k_wmi_mem_req*r=&w->request[i];
		uint32_t size=le32toh(r->size),flags=le32toh(r->flags),units=le32toh(r->units);
		if(flags&~7U)return ENOTSUP;
		if(flags&6)units=34;
		else if(flags&1)units=5;
		if(!size||size>UINT32_MAX-3||!units)return EBADMSG;
		size=(size+3)&~3U;
		if(units>(64U*1024*1024-total)/size)return E2BIG;
		total+=(size_t)size*units;
		struct ath10k_wmi_memory*m=&w->mem[i];
		m->size=(size_t)size*units,m->id=le32toh(r->id);
		for(unsigned j=0;j<i;j++)if(w->mem[j].id==m->id)return EBADMSG;
		if(m->size>dma_max_coherent_size(w->htc->ce->dev))return E2BIG;
		m->data=dma_alloc_coherent(w->htc->ce->dev,m->size,&m->dma);
		if(!m->data)return ENOMEM;
		if(m->dma>=(UINT64_C(1)<<35)||m->size-1>((UINT64_C(1)<<35)-1)-m->dma)return ERANGE;
		memset(m->data,0,m->size);
	}
	w->state=ATH10K_WMI_INIT;
	return 0;
}

static int send_init(struct ath10k_wmi*w){
	uint8_t msg[1024],chunks[ATH10K_WMI_MEM_MAX*20];
	size_t len=4,n_chunks=0;
	uint32_t cmd=htole32(1),init[]={htole32(0x1000000),htole32(53),htole32(0x5f414351),htole32(0x4c4d),0,0,htole32(w->n_request)};
	struct resource_config cfg={
		.vdevs=htole32(4),.peers=htole32(33),.offload_peers=htole32(4),.reorder=htole32(4),
		.peer_keys=htole32(2),.tids=htole32(66),.ast=htole32(16),
		.tx_chain=htole32((1U<<le32toh(w->service.chains))-1),.rx_chain=htole32((1U<<le32toh(w->service.chains))-1),
		.rx_timeout={htole32(100),htole32(100),htole32(100),htole32(40)},
		.scan=htole32(4),.bmiss=htole32(4),.roam=htole32(4),.roam_profiles=htole32(8),
		.dbg=htole32(1024),.wds=htole32(2),.gtk=htole32(2),.msdu=htole32(1056),.frags=htole32(2),
		.tdls_vdevs=htole32(1),.tdls_entries=htole32(32),.beacon=htole32(2),.filters=htole32(5),
		.wow=htole32(22),.keepalive=htole32(6),.sleep_sta=htole32(1),.buffer_sta=htole32(1),
	};
	int r;
	memcpy(msg,&cmd,4);
	for(unsigned i=0;i<w->n_request;i++){
		struct ath10k_wmi_memory*m=&w->mem[i];
		uint32_t v[]={htole32(m->id),htole32(m->dma),htole32(m->size),htole32(m->dma>>32)};
		if((r=ath_tlv_put(chunks,sizeof(chunks),&n_chunks,76,v,sizeof(v))))return r;
	}
	if((r=ath_tlv_put(msg,sizeof(msg),&len,74,init,sizeof(init)))||
		(r=ath_tlv_put(msg,sizeof(msg),&len,75,&cfg,sizeof(cfg)))||
		(r=ath_tlv_put(msg,sizeof(msg),&len,18,chunks,n_chunks)))return r;
	__sync_synchronize();
	return ath10k_htc_send(w->htc,0x100,msg,len,0);
}

int ath10k_wmi_poll(struct ath10k_wmi*w,uint64_t now){
	int r;
	if(w->error)return w->error;
	if(w->state==ATH10K_WMI_SERVICE||w->state==ATH10K_WMI_WAIT){
		if(now>=w->deadline)return w->error=ETIMEDOUT;
		return EAGAIN;
	}
	if(w->state==ATH10K_WMI_ALLOCATE){if((r=allocate_memory(w)))return w->error=r;}
	if(w->state==ATH10K_WMI_INIT){
		r=send_init(w);
		if(r==EAGAIN)return now>=w->deadline?(w->error=ETIMEDOUT):r;
		if(r)return w->error=r;
		w->state=ATH10K_WMI_WAIT,w->deadline=now+10000;
		return EAGAIN;
	}
	struct sk_buff*skb;
	while((skb=skb_dequeue(&w->tx))){
		r=ath10k_htc_send(w->htc,0x100,skb->data,skb->len,0);
		if(r==EAGAIN){skb_queue_head(&w->tx,skb);return 0;}
		kfree_skb(skb);
		if(r)return w->error=r;
	}
	return 0;
}
