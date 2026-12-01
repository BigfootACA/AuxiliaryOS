/* SPDX-License-Identifier: ISC */
/* Copyright (c) 2005-2011 Atheros Communications Inc.
 * Copyright (c) 2011-2017 Qualcomm Atheros, Inc.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<endian.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/time/timer.h>
#include<kernel/core/log.h>
#include"htt.h"

static_assert(sizeof(struct ath10k_rx_descriptor)==360,"WCN3990 RX descriptor");

struct tx_descriptor{
	uint8_t type,flags0;
	uint16_t flags1,length,id;
	uint64_t fragments;
	uint32_t peer;
}__attribute__((packed));
struct ring_setup{
	uint8_t type,rings;
	uint16_t reserved;
	uint64_t index,base;
	uint16_t count,size,flags,initial,offset[10];
}__attribute__((packed));
struct bank_setup{
	uint8_t type,info,banks,size;
	uint64_t base[4];
	struct{uint16_t first,last;}ids[4];
	uint32_t queue;
	uint16_t peers,tids;
	uint8_t record,multiplier,pad[2];
}__attribute__((packed));

static unsigned get16(const uint8_t*p){return p[0]|p[1]<<8;}

int ath10k_htt_alloc(struct ath10k_htt*h,struct ath10k_wmi*w,uint64_t now){
	device*d=w->htc->ce->dev;
	memzero(h,sizeof(*h));
	h->wmi=w;
	h->deadline=now+10000;
	spinlock_init(&h->lock);
	h->ring=dma_alloc_coherent(d,ATH10K_HTT_RX_COUNT*8,&h->ring_dma);
	if(!h->ring)return ENOMEM;
	h->index=dma_alloc_coherent(d,4,&h->index_dma);
	if(!h->index)return ENOMEM;
	h->fragments=dma_alloc_coherent(d,ATH10K_HTT_TX_COUNT*72,&h->fragments_dma);
	if(!h->fragments)return ENOMEM;
	memset(h->ring,0,ATH10K_HTT_RX_COUNT*8),*h->index=0;
	memset(h->fragments,0,ATH10K_HTT_TX_COUNT*72);
	for(unsigned i=0;i<ATH10K_HTT_RX_COUNT;i++){
		h->rx[i].data=dma_alloc_coherent(d,ATH10K_HTT_BUFFER,&h->rx[i].dma);
		if(!h->rx[i].data)return ENOMEM;
		memset(h->rx[i].data,0,ATH10K_HTT_BUFFER);
	}
	h->allocated=true;
	return 0;
}

static int free_buffer(device*d,struct ath10k_htt_buffer*b){
	int r;
	if(!b->data)return 0;
	if((r=dma_free_coherent_checked(d,ATH10K_HTT_BUFFER,b->data,b->dma)))return r;
	*b=(struct ath10k_htt_buffer){0};
	return 0;
}

int ath10k_htt_free(struct ath10k_htt*h,bool stopped){
	int r;
	if(!h||!h->wmi)return EINVAL;
	if(h->published&&!stopped)return EBUSY;
	device*d=h->wmi->htc->ce->dev;
	for(unsigned i=0;i<ATH10K_HTT_TX_COUNT;i++)if((r=free_buffer(d,&h->tx[i])))return r;
	for(unsigned i=0;i<ATH10K_HTT_RX_COUNT;i++)if((r=free_buffer(d,&h->rx[i])))return r;
	if(h->fragments){
		if((r=dma_free_coherent_checked(d,ATH10K_HTT_TX_COUNT*72,h->fragments,h->fragments_dma)))return r;
		h->fragments=NULL;
	}
	if(h->index){if((r=dma_free_coherent_checked(d,4,h->index,h->index_dma)))return r;h->index=NULL;}
	if(h->ring){if((r=dma_free_coherent_checked(d,ATH10K_HTT_RX_COUNT*8,h->ring,h->ring_dma)))return r;h->ring=NULL;}
	h->allocated=h->published=false;
	return 0;
}

static void refill(struct ath10k_htt*h){
	for(unsigned i=0;i<ATH10K_HTT_RX_COUNT&&h->posted<ATH10K_HTT_RX_COUNT/2;i++){
		if(h->rx[i].busy)continue;
		memset(h->rx[i].data,0,sizeof(struct ath10k_rx_descriptor));
		h->rx[i].busy=true;
		h->ring[h->write]=htole64(h->rx[i].dma);
		h->write=(h->write+1)&(ATH10K_HTT_RX_COUNT-1),h->posted++;
	}
	__sync_synchronize();
	*h->index=htole32(h->write);
	__sync_synchronize();
}

static int setup_ring(struct ath10k_htt*h){
	struct ring_setup req={.type=2,.rings=1,.index=htole64(h->index_dma),.base=htole64(h->ring_dma),
		.count=htole16(ATH10K_HTT_RX_COUNT),.size=htole16(ATH10K_HTT_BUFFER),.flags=htole16(0xffff),
		.initial=htole16(h->write)};
#define OFF(_field) htole16(offsetof(struct ath10k_rx_descriptor,_field)/4)
	uint16_t offsets[]={OFF(header),htole16(sizeof(struct ath10k_rx_descriptor)/4),OFF(ppdu_start),OFF(ppdu_end),
		OFF(mpdu_start),OFF(mpdu_end),OFF(msdu_start),OFF(msdu_end),OFF(attention),OFF(frag)};
#undef OFF
	memcpy(req.offset,offsets,sizeof(offsets));
	return ath10k_htc_send(h->wmi->htc,0x300,&req,sizeof(req),0);
}

int ath10k_htt_poll(struct ath10k_htt*h,uint64_t now){
	int r;
	if(h->error)return h->error;
	if(!h->allocated)return EINVAL;
	if(h->state<ATH10K_HTT_RUNNING&&now>=h->deadline)return h->error=ETIMEDOUT;
	if(h->state==ATH10K_HTT_VERSION){
		uint8_t req[4]={0};
		r=ath10k_htc_send(h->wmi->htc,0x300,req,sizeof(req),0);
		if(!r)h->state=ATH10K_HTT_WAIT_VERSION,h->deadline=now+10000;
		return r?:EAGAIN;
	}
	if(h->state==ATH10K_HTT_WAIT_VERSION)return EAGAIN;
	if(h->state==ATH10K_HTT_BANK){
		struct bank_setup req={.type=6,.banks=1,.size=72,.base={htole64(h->fragments_dma)},
			.ids={{0,htole16(ATH10K_HTT_TX_COUNT-1)}},.record=1};
		h->published=true;
		r=ath10k_htc_send(h->wmi->htc,0x300,&req,sizeof(req),0);
		if(!r)h->state=ATH10K_HTT_RING;
		return r?:EAGAIN;
	}
	if(h->state==ATH10K_HTT_RING){
		if(!h->posted)refill(h);
		r=setup_ring(h);
		if(r)return r;
		h->state=ATH10K_HTT_AGGREGATION;
	}
	if(h->state==ATH10K_HTT_AGGREGATION){
		uint8_t req[3]={5,1,1};
		if((r=ath10k_htc_send(h->wmi->htc,0x300,req,sizeof(req),0)))return r;
		h->state=ATH10K_HTT_RUNNING;
		dev_debug(h->wmi->htc->ce->dev,"ath10k HTT TX/RX rings configured");
	}
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	for(unsigned i=0;i<ATH10K_HTT_TX_COUNT;i++)if(h->tx[i].busy&&now>=h->tx[i].deadline){h->error=ETIMEDOUT;break;}
	spinlock_unlock_irqrestore(&h->lock,flags);
	return h->error;
}

static void complete_tx(struct ath10k_htt*h,unsigned id,bool management){
	if(id>=ATH10K_HTT_TX_COUNT){h->error=EBADMSG;return;}
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	struct ath10k_htt_buffer*b=&h->tx[id];
	if(!b->busy||b->mgmt!=management){spinlock_unlock_irqrestore(&h->lock,flags);h->error=EBADMSG;return;}
	/* Keep the slot unavailable until IOMMU teardown also succeeds. */
	struct ath10k_htt_buffer retired=*b;
	spinlock_unlock_irqrestore(&h->lock,flags);
	int r=free_buffer(h->wmi->htc->ce->dev,&retired);
	flags=spinlock_lock_irqsave(&h->lock);
	if(r)h->error=r;
	else *b=(struct ath10k_htt_buffer){0},h->transmitted++;
	spinlock_unlock_irqrestore(&h->lock,flags);
}

void ath10k_htt_management_complete(struct ath10k_htt*h,unsigned id){complete_tx(h,id,true);}

void ath10k_htt_receive(struct ath10k_htt*h,const void*data,size_t len){
	const uint8_t*p=data;
	if(h->error)return;
	if(len<4){h->error=EBADMSG;return;}
	if(p[0]==0){
		if(h->state!=ATH10K_HTT_WAIT_VERSION||p[2]!=3){h->error=ENOTSUP;return;}
		h->state=ATH10K_HTT_BANK;
		dev_debug(h->wmi->htc->ce->dev,"ath10k HTT version %u.%u",p[2],p[1]);
	}else if(p[0]==3){
		if(len<12){h->error=EBADMSG;return;}
		if(!p[1]&&h->peer_state==ATH10K_PEER_CREATING&&!memcmp(h->peer_address,p+4,6)){
			h->peer_id=get16(p+2),h->peer_state=ATH10K_PEER_MAPPED;
		}
	}else if(p[0]==4){
		if((h->peer_state==ATH10K_PEER_MAPPED||h->peer_state==ATH10K_PEER_DELETING)&&
			get16(p+2)==h->peer_id){
			h->peer_state=ATH10K_PEER_NONE,h->peer_id=0;
			memset(h->peer_address,0,6);
		}
	}else if(p[0]==7){
		unsigned count=p[2];
		if(count>(len-4)/2){h->error=EBADMSG;return;}
		for(unsigned i=0;i<count&&!h->error;i++)complete_tx(h,get16(p+4+i*2),false);
	}else if(p[0]==0x12){
		if(len<8){h->error=EBADMSG;return;}
		unsigned count=get16(p+6);
		if(count>(len-8)/12||count>h->posted){h->error=EBADMSG;return;}
		for(unsigned j=0;j<count;j++){
			const uint8_t*entry=p+8+j*12;
			uint64_t address;
			memcpy(&address,entry,8),address=le64toh(address);
			unsigned slot;
			for(slot=0;slot<ATH10K_HTT_RX_COUNT;slot++)if(h->rx[slot].busy&&h->rx[slot].dma==address)break;
			if(slot==ATH10K_HTT_RX_COUNT){h->error=EBADMSG;return;}
			struct ath10k_htt_buffer*b=&h->rx[slot];
			unsigned size=get16(entry+8);
			__sync_synchronize();
			struct ath10k_rx_descriptor*desc=b->data;
			uint32_t attention=le32toh(desc->attention),format=(le32toh(desc->msdu_start[2])>>8)&3;
			if(!(p[1]&0x20)&&!(attention&BIT(31))){h->error=EIO;return;}
			if(!(p[1]&0x20)&&!format&&size>=28&&size<=ATH10K_HTT_BUFFER-sizeof(*desc)&&
				!(attention&(BIT(27)|BIT(30)))&&h->hw){
				struct sk_buff*skb=alloc_skb(size-4,GFP_KERNEL);
				if(skb){
					memcpy(skb_put(skb,size-4),(uint8_t*)b->data+sizeof(*desc),size-4);
					unsigned snr=le32toh(desc->ppdu_start[4])&255;
					*IEEE80211_SKB_RXCB(skb)=(struct ieee80211_rx_status){.freq=h->frequency,
						.signal=((snr<128?(int)snr:0)-95)*100};
					ieee80211_rx_irqsafe(h->hw,skb),h->received++;
				}
			}
			b->busy=false,h->posted--;
		}
		refill(h);
	}
}

int ath10k_htt_transmit(struct ath10k_htt*h,struct sk_buff*skb){
	device*d=h->wmi->htc->ce->dev;
	unsigned id;
	int r=0;
	bool management=skb->len>=24&&!(skb->data[0]&0x0c);
	if(h->state!=ATH10K_HTT_RUNNING||h->error){r=h->error?:ENETDOWN;goto out;}
	if(skb->len<24||skb->len>ATH10K_HTT_BUFFER){r=EMSGSIZE;goto out;}
	uintn_t flags=spinlock_lock_irqsave(&h->lock);
	for(id=0;id<ATH10K_HTT_TX_COUNT;id++)if(!h->tx[id].busy&&!h->tx[id].data)break;
	if(id<ATH10K_HTT_TX_COUNT){
		h->tx[id].busy=true,h->tx[id].mgmt=management,h->tx[id].deadline=timer_read_milliseconds()+10000;
	}
	spinlock_unlock_irqrestore(&h->lock,flags);
	if(id==ATH10K_HTT_TX_COUNT){r=EAGAIN;goto out;}
	struct ath10k_htt_buffer*b=&h->tx[id];
	b->data=dma_alloc_coherent(d,ATH10K_HTT_BUFFER,&b->dma);
	if(!b->data){b->busy=false;r=ENOMEM;goto out;}
	memset(b->data,0,ATH10K_HTT_BUFFER),memcpy(b->data,skb->data,skb->len);
	if(management){
		uint8_t msg[128]={0};
		size_t used=0,n=MIN((size_t)skb->len,64U),padded=(n+3)&~(size_t)3;
		struct{uint32_t vdev,id,freq;uint64_t dma;uint32_t length,buffer;}__attribute__((packed)) req={
			.id=htole32(id),.dma=htole64(b->dma),.length=htole32(skb->len),.buffer=htole32(padded)};
		r=ath_tlv_put(msg,sizeof(msg),&used,422,&req,sizeof(req));
		if(!r)r=ath_tlv_put(msg,sizeof(msg),&used,17,b->data,padded);
		__sync_synchronize();
		if(!r)r=ath10k_wmi_command(h->wmi,0x7008,msg,used);
	}else{
		uint8_t msg[84]={0};
		size_t prefetch=(MIN((size_t)skb->len,50U)+3)&~(size_t)3;
		uint8_t*fragment=h->fragments+id*72;
		uint32_t low=htole32(b->dma);
		uint16_t high=htole16(b->dma>>32),length=htole16(skb->len);
		memset(fragment,0,72),memcpy(fragment+24,&low,4),memcpy(fragment+28,&high,2),memcpy(fragment+30,&length,2);
		struct tx_descriptor req={.type=1,.flags0=7,.flags1=htole16((16<<6)|BIT(11)|BIT(15)),
			.length=length,.id=htole16(id),.fragments=htole64(h->fragments_dma+id*72),.peer=htole32(0xffff)};
		memcpy(msg,&req,sizeof(req)),memcpy(msg+sizeof(req),b->data,prefetch);
		__sync_synchronize();
		r=ath10k_htc_send(h->wmi->htc,0x300,msg,sizeof(req)+prefetch,id);
	}
	if(r){int cleanup=free_buffer(d,b);if(cleanup)h->error=cleanup;}
out:
	kfree_skb(skb);
	return r;
}
