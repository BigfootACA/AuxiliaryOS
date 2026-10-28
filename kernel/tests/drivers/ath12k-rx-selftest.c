/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-rx-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

struct capture{
	unsigned calls,length,frequency;
	uint8_t data[64];
	struct ath12k_ring*rollback;
};

static void receive(void*context,const struct ath12k_rx_info*info){
	struct capture*c=context;
	c->calls++,c->length=info->length,c->frequency=info->frequency;
	memcpy(c->data,info->data,MIN(info->length,sizeof(c->data)));
	if(c->rollback)*(uint32_t*)c->rollback->remote.cpu=htole32(c->rollback->position);
}

static void put32(void*data,unsigned offset,uint32_t value){
	value=htole32(value);
	memcpy(data+offset,&value,4);
}

static uint32_t*entry(struct ath12k_ring*ring,dma_addr_t dma,unsigned id,unsigned rbm){
	uint32_t*desc=(uint32_t*)ring->desc.cpu+ring->position;
	memset(desc,0,ring->layout.words*4);
	desc[0]=htole32(dma),desc[1]=htole32((dma>>32)|(rbm<<8)|(id<<12));
	*(uint32_t*)ring->remote.cpu=htole32((ring->position+ring->layout.words)%ring->total);
	return desc;
}

static int prepare(struct ath12k_pci*ar,struct ath12k_dp**owner){
	int r=ath12k_dp_alloc(ar,owner);
	if(r)return r;
	struct ath12k_dp*dp=*owner;
	if((r=ath12k_dp_program(dp,0x17a50040,7,0,1)))return r;
	dp->htt_version=true;
	if((r=ath12k_dp_rx_start(dp)))return r;
	struct ath12k_ring*refill=&dp->ring[ATH12K_DP_REFILL];
	*(uint32_t*)refill->remote.cpu=htole32(refill->position);
	return 0;
}

static int rx_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_hw_params params;
	struct ath12k_dp_config config;
	struct ath12k_dp*dp=NULL;
	struct ath12k_packet*found;
	unsigned checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	for(unsigned chip=0;chip<2;chip++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		check(!prepare(&ar,&dp));
		dma_addr_t queue,previous=0;
		for(unsigned i=0;i<16;i++){
			check(!ath12k_dp_reorder(dp,&queue)&&queue!=previous&&!(queue&127));
			uint32_t*words=dp->reorder[i].cpu;
			check(le32toh(words[0])==0xddbeef84&&le32toh(words[1])==16);
			check(le32toh(words[2])==(BIT(0)|BIT(1)|(3U<<5)|BIT(8)|BIT(27))&&!words[3]);
			previous=queue;
		}
		check(ath12k_dp_reorder(dp,&queue)==ENOSPC&&dp->num_reorder==16);
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp->reorder[0].cpu);
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REFILL];
		struct ath12k_packet*first=&dp->rx->packet[0];
		unsigned first_cookie=first->cookie,posted=ring->count-1;
		check(dp->rx_posted==posted);
		*(uint32_t*)ring->remote.cpu=0;
		/* Firmware draining refill entries does not complete their packets. */
		for(unsigned mac=0;mac<dp->config->num_mac;mac++){
			unsigned left=dp->config->rx_mac_entries;
			while(left){
				unsigned n=MIN(left,ring->count-1);
				unsigned tail=le32toh(*(uint32_t*)ring->remote.cpu);
				*(uint32_t*)ring->remote.cpu=htole32((tail+n*ring->layout.words)%ring->total);
				check(!ath12k_dp_rx_poll(dp,100));
				posted+=n,left-=n;
				check(dp->rx_posted==posted);
				check(!ath12k_packet_lookup(dp->rx,first_cookie,first->dma,&found)&&found==first);
			}
		}
		check(posted<dp->rx->count);
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<8;phase++){
		params=*ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		config=*params.dp,config.rx_buffers=512,params.dp=&config,ar.hw=&params;
		check(!prepare(&ar,&dp));
		check(dp->rx_active&&dp->rx_posted==512);
		check(ath12k_packet_reserve(dp->rx,&found)==ENOSPC&&!found);
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp->rx->published);
		struct ath12k_packet*p=&dp->rx->packet[0];
		unsigned old_cookie=p->cookie;
		dma_addr_t dma=p->dma;
		if(phase<2||phase==5){
			struct ath12k_ring*ring=&dp->ring[ATH12K_DP_REO];
			entry(ring,dma,old_cookie,6);
			check(!ath12k_dp_rx_poll(dp,100)&&!ring->position&&dp->rx_posted==512);
			check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)&&found==p);
			if(phase==1){
				check(ath12k_dp_rx_poll(dp,1100)==ETIMEDOUT&&!ring->position&&dp->rx_posted==512);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
			}else{
				const struct ath12k_rx_layout*l=dp->config->rx_layout;
				struct capture capture={.rollback=phase==5?ring:NULL};
				put32(p->cpu,0,197U<<1);
				put32(p->cpu,l->mpdu-l->tag_bytes,194U<<1);
				put32(p->cpu,l->msdu+40,(BIT(12)|BIT(13))<<16);
				put32(p->cpu,l->msdu+72,64);
				put32(p->cpu,l->msdu+76,1U<<8);
				put32(p->cpu,l->msdu+100,(5180U<<16)|36);
				put32(p->cpu,l->msdu+124,BIT(31)|BIT(10));
				memset(p->cpu+l->size,0xa5,64);
				dp->receive=receive,dp->receive_context=&capture;
				if(phase==5){
					check(ath12k_dp_rx_poll(dp,200)==EIO&&!ring->position&&dp->rx_posted==511);
					check(dp->ring[ATH12K_DP_REFILL].position==1024&&capture.calls==1);
					check(((uint8_t*)p->cpu)[l->size]==0xa5);
					check(ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)==EBADMSG);
					struct ath12k_packet*other=&dp->rx->packet[1];
					check(!ath12k_packet_lookup(dp->rx,other->cookie,other->dma,&found));
				}else{
					check(!ath12k_dp_rx_poll(dp,200)&&ring->position==8&&dp->rx_posted==512);
					check(capture.calls==1&&capture.length==64&&capture.frequency==5180);
					check(capture.data[0]==0xa5&&capture.data[63]==0xa5&&dp->rx_packets==1);
					check(p->cookie!=old_cookie&&!memcmp(p->cpu,(uint8_t[64]){0},64));
					check(ath12k_packet_lookup(dp->rx,old_cookie,dma,&found)==EBADMSG);
					entry(ring,dma,old_cookie,6);
					check(ath12k_dp_rx_poll(dp,300)==EBADMSG&&ring->position==8&&dp->rx_posted==512);
					check(!ath12k_packet_lookup(dp->rx,p->cookie,dma,&found));
				}
			}
		}else if(phase>=6){
			struct ath12k_ring*ring=&dp->ring[phase==6?ATH12K_DP_EXCEPTION:ATH12K_DP_RX_RELEASE];
			uint32_t*desc=entry(ring,dma,old_cookie,6);
			if(phase==7)desc[2]=htole32(1);
			check(!ath12k_dp_rx_poll(dp,100)&&ring->position==8&&dp->rx_posted==512);
			check(dp->rx_dropped==1&&!dp->rx_packets&&p->cookie!=old_cookie);
		}else{
			struct ath12k_ring*ring=&dp->ring[ATH12K_DP_RX_ERROR];
			struct ath12k_ring*release=&dp->ring[ATH12K_DP_RELEASE];
			uint32_t*link=dp->banks[0].cpu;
			link[8]=htole32(dma),link[9]=htole32((dma>>32)|(6U<<8)|(old_cookie<<12));
			entry(ring,dp->banks[0].dma,1,1);
			if(phase==2){
				struct ath12k_packet*unused=&dp->rx->packet[1];
				unsigned unused_cookie=unused->cookie;
				link[16]=htole32(unused->dma);
				link[17]=htole32((unused->dma>>32)|(6U<<8)|(unused_cookie<<12));
				release->position=(release->count-1)*release->layout.words;
				check(!ath12k_dp_rx_poll(dp,100)&&!ring->position&&dp->rx_posted==512);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
				*(uint32_t*)release->remote.cpu=htole32(release->position);
				check(!ath12k_dp_rx_poll(dp,200)&&ring->position==8&&dp->rx_posted==512);
				uint32_t*returned=(uint32_t*)release->desc.cpu+(release->count-1)*release->layout.words;
				check(le32toh(returned[0])==(uint32_t)dp->banks[0].dma&&le32toh(returned[2])==68);
				check(dp->rx_dropped==1&&p->cookie!=old_cookie);
				check(!ath12k_packet_lookup(dp->rx,unused_cookie,unused->dma,&found));
				*(uint32_t*)release->remote.cpu=htole32(release->position);
				link[8]=htole32(dma),link[9]=htole32((dma>>32)|(6U<<8)|(p->cookie<<12));
				link[1]=htole32(dp->banks[0].dma);
				link[2]=htole32((dp->banks[0].dma>>32)|(1U<<8)|(1U<<12));
				entry(ring,dp->banks[0].dma,1,1);
				check(ath12k_dp_rx_poll(dp,300)==EBADMSG&&ring->position==8&&dp->rx_posted==512);
				check(!ath12k_packet_lookup(dp->rx,p->cookie,dma,&found));
			}else{
				if(phase==3)link[8]=htole32(dma+1);
				else link[12]=link[8],link[13]=link[9];
				check(ath12k_dp_rx_poll(dp,100)==EBADMSG&&!ring->position&&!release->position);
				check(dp->rx_posted==512&&!dp->rx_dropped);
				check(!ath12k_packet_lookup(dp->rx,old_cookie,dma,&found));
			}
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	log_info("ath12k RX ownership self-test: %u checks passed",checks);
	r=0;
out:
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_rx,"ath12k-rx","ath12k RX DMA ownership and error backpressure",rx_selftest,SELFTEST_DEFAULT);
