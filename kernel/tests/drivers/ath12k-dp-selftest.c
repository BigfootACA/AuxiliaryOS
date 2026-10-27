/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-dp-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

static uint32_t word(const void*buffer,size_t offset){
	uint32_t value;
	memcpy(&value,buffer+offset,4);
	return le32toh(value);
}

static void put32(void*buffer,size_t offset,uint32_t value){
	value=htole32(value);
	memcpy(buffer+offset,&value,4);
}

static int dp_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_dp*dp=NULL;
	struct ath12k_dp_config bad;
	struct ath12k_hw_params params;
	struct ath12k_ring_layout layout;
	uint32_t value;
	uint8_t packet[80];
	static uint8_t frame[2048];
	struct ath12k_rx_info info;
	size_t length;
	unsigned count,checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	for(unsigned chip=0;chip<2;chip++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		check(ar.hw&&ar.hw->dp);
		const struct ath12k_dp_config*c=ar.hw->dp;
		const struct ath12k_rx_layout*l=c->rx_layout;
		check(l&&l->size==(chip?392U:400U)&&l->msdu==(chip?4U:8U));
		check(l->mpdu==(chip?144U:152U)&&l->header==(chip?264U:272U));
		memset(frame,0,sizeof(frame));
		check(ath12k_rx_decode(l,frame,l->size-1,&info)==EMSGSIZE&&!info.data);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EAGAIN&&!info.data);
		put32(frame,0,197U<<1);
		put32(frame,chip?140:144,194U<<1);
		put32(frame,l->msdu+124,BIT(31)|BIT(10));
		put32(frame,l->msdu+40,(BIT(12)|BIT(13)|BIT(10))<<16);
		put32(frame,l->msdu+72,64);
		put32(frame,l->msdu+76,1U<<8);
		put32(frame,l->msdu+100,(5180U<<16)|36);
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.length==64);
		check(info.data==frame+l->size+1&&info.first&&info.last&&info.format==1);
		check(info.frequency==5180&&!info.encrypted&&!info.decrypted&&info.cipher==7);
		put32(frame,l->mpdu+l->info4,BIT(9)|BIT(18));
		put32(frame,l->mpdu+l->info2,(6U<<2)|(7U<<15));
		put32(frame,l->mpdu+l->info5,2);
		put32(frame,l->mpdu+l->pn,0x04030201);
		put32(frame,l->mpdu+l->pn+4,0x0605);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+124,BIT(31));
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info));
		check(info.encrypted&&info.decrypted&&info.cipher==6&&info.tid==7&&info.key==2);
		check(info.pn==0x060504030201ULL);
		put32(frame,l->mpdu+l->info2,(7U<<2)|(7U<<15));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG&&!info.data);
		put32(frame,l->mpdu+l->info2,7U<<15);
		check(!ath12k_rx_decode(l,frame,sizeof(frame),&info)&&info.decrypted&&!info.cipher);
		put32(frame,l->mpdu+l->info2,(15U<<2)|(7U<<15));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->mpdu+l->info2,(6U<<2)|(7U<<15));
		put32(frame,l->mpdu+l->info4,BIT(18));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->mpdu+l->info4,BIT(9)|BIT(18));
		check(!ath12k_rx_decode(l,frame,l->size+65,&info));
		check(ath12k_rx_decode(l,frame,l->size+64,&info)==EMSGSIZE);
		put32(frame,l->msdu+124,BIT(31)|(3U<<10));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+124,BIT(31));
		put32(frame,l->msdu+120,BIT(31));
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		put32(frame,l->msdu+120,0);
		put32(frame,l->msdu+72,2048);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EMSGSIZE);
		put32(frame,l->msdu+72,64);
		put32(frame,chip?140:144,0);
		check(ath12k_rx_decode(l,frame,sizeof(frame),&info)==EBADMSG);
		check(!ath12k_dp_link_entries(c,&count)&&count==8192);
		check(!ath12k_dp_layout(c,ATH12K_DP_REO,&layout,&count)&&layout.destination&&count==2048);
		check(layout.config==(chip?0xa38500U:0xa384e4U)&&layout.doorbell==0xa3b04c);
		check(!ath12k_dp_layout(c,ATH12K_DP_COMMAND,&layout,&count)&&layout.words==(chip?10U:12U));
		check(!ath12k_dp_layout(c,ATH12K_DP_REFILL,&layout,&count)&&layout.firmware&&layout.id==160&&count==4096);
		check(!ath12k_dp_layout(c,ATH12K_DP_RX_MAC+1,&layout,&count)&&layout.id==169);
		check(ath12k_dp_layout(c,ATH12K_DP_TX+3,&layout,&count)==ENOENT);
		check(ath12k_dp_layout(c,ATH12K_DP_RING_COUNT,&layout,&count)==EINVAL);
		check(!ath12k_dp_alloc(&ar,&dp));
		check(ath12k_dp_alloc(&ar,&dp)==EBUSY);
		check(dp->link_entries==8192&&dp->num_banks&&dp->banks[0].cpu);
		check(dp->rx&&dp->rx->ready&&dp->rx->count==512&&dp->rx->bytes==2048);
		check(!ath12k_pci_write32(&ar,c->reo_base+c->reo_cookie,BIT(19)|BIT(20)|BIT(7)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x94,BIT(8)|BIT(1)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x90,BIT(0)|BIT(1)|BIT(3)|BIT(16)));
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1)&&dp->ready);
		check(!ath12k_pci_read32(&ar,c->reo_base+c->reo_cookie,&value)&&value==BIT(7));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x94,&value)&&value==BIT(1));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x90,&value)&&value==BIT(16));
		check(!ath12k_pci_read32(&ar,c->reo_base+0xc,&value)&&value==0x43214321);
		check(dp->ring[ATH12K_DP_IDLE].position==(dp->link_entries-1)*2);
		uint32_t*desc=dp->ring[ATH12K_DP_IDLE].desc.cpu;
		check(le32toh(desc[0])==(uint32_t)dp->banks[0].dma);
		check(le32toh(desc[1])==((dp->banks[0].dma>>32)|(1U<<8)|(1U<<12)));
		check(!desc[(dp->link_entries-1)*2]&&!desc[(dp->link_entries-1)*2+1]);
		struct ath12k_ring*command=&dp->ring[ATH12K_DP_COMMAND];
		check(le32toh(((uint32_t*)command->desc.cpu)[c->command_header])==1);
		check(le32toh(((uint32_t*)command->desc.cpu)[255*c->command_words+c->command_header])==256);
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp&&dp->banks[0].cpu);
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1));
		check(ath12k_dp_program(dp,0x17a50040,8,0,1)==EBUSY);
		check(!ath12k_htt_version_request(packet,sizeof(packet),&length)&&length==8);
		check(!word(packet,0)&&word(packet,4)==0x20405);
		check(ath12k_htt_version_request(packet,7,&length)==EMSGSIZE&&!length);
		check(ath12k_htt_ring_command(dp,ATH12K_DP_REFILL,packet,sizeof(packet),&length)==ENOTCONN);
		value=htole32(0x020100);
		check(ath12k_htt_event(dp,&value,4)==ENOTSUP&&!dp->htt_version);
		value=htole32(0x030100);
		check(ath12k_htt_event(dp,&value,3)==EBADMSG&&!dp->htt_version);
		check(!ath12k_htt_event(dp,&value,4)&&dp->htt_major==3&&dp->htt_minor==1);
		check(ath12k_htt_event(dp,&value,4)==EPROTO);
		check(!ath12k_htt_rx_filter(dp,0,packet,sizeof(packet),&length)&&length==68);
		check(word(packet,0)==0x1400010c&&word(packet,4)==2048);
		check(!word(packet,8)&&!word(packet,12)&&word(packet,16)==BIT(24));
		check(word(packet,20)==(BIT(18)|BIT(21)|BIT(24))&&word(packet,24)==13);
		check(word(packet,28)==((chip?392U:400U)|((chip?264U:272U)<<16)));
		check(word(packet,32)==((chip?140U:144U)<<16)&&!word(packet,36));
		check(!word(packet,44)&&!word(packet,48)&&!word(packet,52)&&!word(packet,64));
		check(!ath12k_htt_rx_filter(dp,1,packet,sizeof(packet),&length)&&word(packet,0)==0x1400020c);
		check(ath12k_htt_rx_filter(dp,2,packet,sizeof(packet),&length)==EINVAL&&!length);
		check(ath12k_htt_rx_filter(dp,0,packet,67,&length)==EMSGSIZE&&!length);
		check(ath12k_htt_ring_command(dp,ATH12K_DP_REO,packet,sizeof(packet),&length)==EINVAL);
		for(unsigned type=ATH12K_DP_REFILL;type<ATH12K_DP_RING_COUNT;type++){
			struct ath12k_ring*ring=&dp->ring[type];
			if(!ring->ar)continue;
			check(!ath12k_htt_ring_command(dp,type,packet,sizeof(packet),&length)&&length==52);
			unsigned header=type==ATH12K_DP_REFILL?0x0205000b:
				type<ATH12K_DP_RX_ERROR?0x0100000b|((type-ATH12K_DP_RX_MAC+1)<<8):
				0x0007000b|((type-ATH12K_DP_RX_ERROR+1)<<8);
			check(word(packet,0)==header);
			check(word(packet,4)==(uint32_t)ring->desc.dma&&word(packet,8)==ring->desc.dma>>32);
			dma_addr_t hp=ring->layout.destination?ring->remote.dma:ring->local.dma;
			dma_addr_t tp=ring->layout.destination?ring->local.dma:ring->remote.dma;
			check(word(packet,16)==(uint32_t)hp&&word(packet,20)==hp>>32);
			check(word(packet,24)==(uint32_t)tp&&word(packet,28)==tp>>32);
			check(word(packet,12)==(ring->total|(ring->layout.words<<16)|
				(type>=ATH12K_DP_RX_MAC&&type<ATH12K_DP_RX_ERROR?BIT(25):0)));
			check(word(packet,32)==(type==ATH12K_DP_REFILL?0:0x17a50040)&&
				word(packet,40)==(type==ATH12K_DP_REFILL?0:7));
			check(ath12k_htt_ring_command(dp,type,packet,51,&length)==EMSGSIZE&&!length);
			ring->local.dma|=1;
			check(ath12k_htt_ring_command(dp,type,packet,sizeof(packet),&length)==ERANGE);
			ring->local.dma&=~1ULL;
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	params=*ar.hw,bad=*ar.hw->dp;
	params.dp=&bad,ar.hw=&params;
	bad.tids=0;
	check(ath12k_dp_link_entries(&bad,&count)==EINVAL);
	bad.tids=UINT32_MAX;
	check(ath12k_dp_link_entries(&bad,&count)==E2BIG);
	bad.tids=32,bad.tx_completion[1]=bad.tx_completion[0];
	check(ath12k_dp_alloc(&ar,&dp)==EEXIST&&!dp);
	log_info("ath12k datapath resource self-test: %u checks passed",checks);
	r=0;
out:
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_dp,"ath12k-dp","ath12k DMA ring resources and reset ownership",dp_selftest,SELFTEST_DEFAULT);
