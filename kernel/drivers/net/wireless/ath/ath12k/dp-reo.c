/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"pci.h"
#include"dp.h"

int ath12k_dp_reorder(struct ath12k_dp*dp,unsigned tid,dma_addr_t*address){
	struct ath12k_dma_buf*b;
	uint32_t*words;
	int r;
	if(!dp||!address||tid>=ATH12K_DP_PEER_TIDS)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(dp->num_reorder>=ARRAY_SIZE(dp->reorder))return ENOSPC;
	b=&dp->reorder[dp->num_reorder];
	if((r=ath12k_dma_alloc(pci_dma_device(dp->ar->pdev),b,tid==16?128:512)))return r;
	/* Retain every published queue until endpoint DMA has stopped. */
	dp->num_reorder++;
	if((b->dma&127)||b->dma>>40)return ERANGE;
	unsigned ac=tid==0||tid==3?0:tid==1||tid==2?1:tid==4||tid==5?2:3;
	words=b->cpu;
	words[0]=htole32(0xddbeef84),words[1]=htole32(tid);
	words[2]=htole32(BIT(0)|BIT(1)|(ac<<5)|(tid==16?BIT(8):BIT(11))|BIT(27));
	if(tid!=16){
		words[32]=htole32(0xadbeef94);
		words[64]=htole32(0xbdbeef94);
		words[96]=htole32(0xcdbeef94);
	}
	__atomic_thread_fence(__ATOMIC_RELEASE);
	*address=b->dma;
	return 0;
}

int ath12k_dp_replay(struct ath12k_dp*dp,dma_addr_t address,bool enable,unsigned*number){
	struct ath12k_ring*ring;
	uint32_t*desc,*body;
	unsigned index,i;
	int r;
	if(!dp||!number)return EINVAL;
	*number=0;
	if(!dp->ready)return ENOTCONN;
	if(dp->replay_result.pending||dp->replay_result.done)return EBUSY;
	for(i=0;i<dp->num_reorder;i++)if(dp->reorder[i].dma==address)break;
	if(i==dp->num_reorder)return ENOENT;
	ring=&dp->ring[ATH12K_DP_COMMAND];
	while(!(r=ath12k_ring_reap(ring,&index)));
	if(r!=EAGAIN)return r;
	if((r=ath12k_ring_get(ring,(void**)&desc,&index)))return r;
	memset(desc,0,ring->layout.words*4);
	desc[0]=htole32((339U<<1)|(36U<<10));
	body=desc+dp->config->command_header;
	body[0]=htole32((index+1)|BIT(16)),body[1]=htole32(address);
	body[2]=htole32((address>>32)|BIT(19)|BIT(23)|BIT(25)|BIT(29)|BIT(30));
	body[3]=htole32(enable?BIT(27):0),body[4]=htole32(enable?BIT(10):0);
	if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
	*number=index+1;
	dp->replay_result=(struct ath12k_reo_result){.number=*number,.pending=true};
	return 0;
}

static int status_poll(struct ath12k_dp*dp){
	struct ath12k_ring*ring;
	uint32_t*desc;
	unsigned index;
	int r;
	ring=&dp->ring[ATH12K_DP_STATUS];
	if((r=ath12k_ring_get(ring,(void**)&desc,&index)))return r;
	unsigned tag=(le32toh(desc[0])>>1)&511;
	unsigned length=(le32toh(desc[0])>>10)&4095;
	unsigned status=le32toh(desc[dp->config->status_header]);
	struct ath12k_reo_result*out=tag==172?&dp->replay_result:tag==285?&dp->queue_result:NULL;
	unsigned minimum=(dp->config->status_header-dp->config->command_header)*4+(tag==285?104:8);
	if(out&&out->pending&&(status&65535)==out->number){
		out->error=length<minimum||length>(ring->layout.words-dp->config->command_header)*4?EPROTO:
			(status>>26)&3?EIO:0;
		if(!out->error&&tag==285)for(unsigned i=0;i<26;i++)
			out->words[i]=le32toh(desc[dp->config->status_header+i]);
		out->pending=false,out->done=true;
	}else{
		dp->reo_unmatched++;
		if(tag!=285&&dp->replay_result.pending){
			dp->replay_result.error=EPROTO,dp->replay_result.pending=false,dp->replay_result.done=true;
		}
	}
	if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
	return 0;
}

int ath12k_dp_replay_status(struct ath12k_dp*dp,unsigned number){
	int r;
	if(!dp||!number||number>256||number!=dp->replay_result.number)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(!dp->replay_result.done)if((r=status_poll(dp)))return r;
	if(!dp->replay_result.done)return EAGAIN;
	dp->replay_result.done=false;
	return dp->replay_result.error;
}

int ath12k_dp_queue_stats(struct ath12k_dp*dp,dma_addr_t address,unsigned*number){
	struct ath12k_ring*ring;
	uint32_t*desc,*body;
	unsigned index,i;
	int r;
	if(!dp||!number)return EINVAL;
	*number=0;
	if(!dp->ready)return ENOTCONN;
	if(dp->queue_result.pending||dp->queue_result.done)return EBUSY;
	for(i=0;i<dp->num_reorder;i++)if(dp->reorder[i].dma==address)break;
	if(i==dp->num_reorder)return ENOENT;
	ring=&dp->ring[ATH12K_DP_COMMAND];
	while(!(r=ath12k_ring_reap(ring,&index)));
	if(r!=EAGAIN)return r;
	if((r=ath12k_ring_get(ring,(void**)&desc,&index)))return r;
	memset(desc,0,ring->layout.words*4);
	desc[0]=htole32((281U<<1)|((ring->layout.words-dp->config->command_header)*4<<10));
	body=desc+dp->config->command_header;
	body[0]=htole32((index+1)|BIT(16)),body[1]=htole32(address),body[2]=htole32(address>>32);
	if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
	*number=index+1;
	dp->queue_result=(struct ath12k_reo_result){.number=*number,.pending=true};
	return 0;
}

int ath12k_dp_queue_status(struct ath12k_dp*dp,unsigned number,struct ath12k_reo_result*out){
	int r;
	if(!dp||!out||!number||number!=dp->queue_result.number)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(!dp->queue_result.done)if((r=status_poll(dp)))return r;
	if(!dp->queue_result.done)return EAGAIN;
	*out=dp->queue_result;
	dp->queue_result.done=false;
	return out->error;
}
