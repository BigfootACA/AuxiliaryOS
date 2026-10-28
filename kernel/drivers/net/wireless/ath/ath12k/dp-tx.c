/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include"pci.h"
#include"dp.h"

static int reap(struct ath12k_ring*ring){
	unsigned index;
	int r;
	while(!(r=ath12k_ring_reap(ring,&index)));
	return r==EAGAIN?0:r;
}

int ath12k_dp_tx_bank(struct ath12k_dp*dp,unsigned bank){
	uint32_t value,address;
	uint32_t config=(ATH12K_TX_NATIVE<<1)|BIT(9)|BIT(11)|BIT(14);
	int r;
	if(!dp||!dp->config||bank>=dp->config->tx_banks||bank>=64)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(dp->tx_banks&(1ULL<<bank))return 0;
	address=dp->config->tx_bank_base+bank*4;
	if((r=ath12k_pci_write32(dp->ar,address,config)))return r;
	if((r=ath12k_pci_read32(dp->ar,address,&value)))return r;
	if(value!=config)return EIO;
	dp->tx_banks|=1ULL<<bank;
	return 0;
}

int ath12k_dp_tx(struct ath12k_dp*dp,const struct ath12k_tx_request*request,
	const void*data,size_t length){
	struct ath12k_packet*p;
	struct ath12k_ring*ring=NULL;
	void*desc=NULL;
	unsigned selected=0,index;
	int r,cancel;
	if(!dp||!request||!dp->config||!data||request->bank>=64||
		request->vdev>=dp->config->vdevs)return EINVAL;
	if(request->encap!=ATH12K_TX_NATIVE)return EOPNOTSUPP;
	if(!dp->ready||!dp->htt_version||!dp->tx||!(dp->tx_banks&(1ULL<<request->bank)))return ENOTCONN;
	r=ath12k_packet_reserve(dp->tx,&p);
	if(r)return r==ENOSPC?EAGAIN:r;
	for(unsigned i=0;i<dp->config->num_tx;i++){
		selected=(dp->tx_cursor+i)%dp->config->num_tx;
		ring=&dp->ring[ATH12K_DP_TX+selected];
		if((r=reap(ring)))goto fail;
		r=ath12k_ring_get(ring,&desc,&index);
		if(r!=EAGAIN)break;
	}
	if(r)goto fail;
	r=ath12k_tx_descriptor(p,dp->tx->bytes,request,dp->config->tx_rbm[selected],
		data,length,desc,ring->layout.words*4);
	if(r)goto fail;
	index=p-dp->tx->packet;
	dp->tx_owner[index]=(struct ath12k_tx_owner){.ring=selected,.length=length};
	if((r=ath12k_packet_publish(dp->tx,p->cookie)))goto fail;
	if(dp->tx_queued<8)dev_info(dp->ar->mhi.cntrl_dev,
		"ath12k data TX: length %zu encap %u cipher %u ring %u queued %llu completed %llu",
		length,request->encap,request->cipher,selected,
		(unsigned long long)dp->tx_queued,(unsigned long long)dp->tx_completed);
	dp->tx_posted++;
	if(ath12k_ring_advance(ring))return EIO;
	dp->tx_cursor=selected,dp->tx_queued++;
	return 0;
fail:
	cancel=ath12k_packet_cancel(dp->tx,p->cookie);
	return cancel?:r;
}

int ath12k_dp_tx_poll(struct ath12k_dp*dp){
	unsigned budget=256;
	int r;
	if(!dp||!dp->ready||!dp->tx)return ENOTCONN;
	for(unsigned n=0;n<dp->config->num_tx&&budget;n++){
		unsigned queue=(dp->tx_complete_cursor+n)%dp->config->num_tx;
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_COMPLETE+queue];
		while(budget){
			struct ath12k_tx_result result;
			struct ath12k_packet*p;
			void*desc;
			unsigned index;
			r=ath12k_ring_get(ring,&desc,&index);
			if(r==EAGAIN)break;
			if(r)return r;
			if((r=ath12k_tx_completion(desc,ring->layout.words*4,&result)))return r;
			if(result.dma<ATH12K_TX_PREFIX)return EBADMSG;
			dma_addr_t address=result.dma-ATH12K_TX_PREFIX;
			if((r=ath12k_packet_lookup(dp->tx,result.cookie,address,&p)))return r;
			index=p-dp->tx->packet;
			if(!dp->tx_posted||dp->tx_owner[index].ring!=queue)return EBADMSG;
			if((r=ath12k_packet_complete(dp->tx,result.cookie,address)))return r;
			if(dp->tx_completed<8)dev_info(dp->ar->mhi.cntrl_dev,
				"ath12k data completion: module %u reason %u queued %llu completed %llu",
				result.module,result.reason,(unsigned long long)dp->tx_queued,
				(unsigned long long)dp->tx_completed);
			dp->tx_posted--,dp->tx_completed++;
			if(result.module)dp->tx_fw_completed++;
			else if(!result.reason)dp->tx_acked++;
			else dp->tx_failed++;
			if((r=ath12k_ring_advance(ring)))return r==EAGAIN?EIO:r;
			budget--;
		}
		if(!budget){
			dp->tx_complete_cursor=(queue+1)%dp->config->num_tx;
			return 0;
		}
	}
	dp->tx_complete_cursor=(dp->tx_complete_cursor+1)%dp->config->num_tx;
	return 0;
}
