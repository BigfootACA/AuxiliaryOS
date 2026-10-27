/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"dp.h"

int ath12k_htt_version_request(void*data,size_t capacity,size_t*length){
	uint32_t request[]={htole32(0),htole32(5|(4U<<8)|(2U<<16))};
	if(!data||!length)return EINVAL;
	*length=0;
	if(capacity<sizeof(request))return EMSGSIZE;
	memcpy(data,request,sizeof(request));
	*length=sizeof(request);
	return 0;
}

int ath12k_htt_event(struct ath12k_dp*dp,const void*data,size_t length){
	uint32_t value;
	if(!dp||!data||length<4)return EBADMSG;
	memcpy(&value,data,4);
	value=le32toh(value);
	if(value&255)return 0;
	if(dp->htt_version)return EPROTO;
	if(((value>>16)&255)!=3)return ENOTSUP;
	dp->htt_major=(value>>16)&255,dp->htt_minor=(value>>8)&255;
	dp->htt_version=true;
	return 0;
}

int ath12k_htt_ring_command(const struct ath12k_dp*dp,unsigned type,
	void*data,size_t capacity,size_t*length){
	uint32_t packet[13]={0};
	unsigned id,kind,mac;
	dma_addr_t hp,tp,msi;
	if(!dp||!data||!length||type>=ATH12K_DP_RING_COUNT)return EINVAL;
	*length=0;
	if(!dp->ready||!dp->htt_version)return ENOTCONN;
	const struct ath12k_ring*ring=&dp->ring[type];
	if(!ring->ar||!ring->ready||!ring->layout.firmware)return EINVAL;
	if(type==ATH12K_DP_REFILL)id=5,kind=2,mac=0;
	else if(type>=ATH12K_DP_RX_MAC&&type<ATH12K_DP_RX_ERROR)
		id=0,kind=1,mac=type-ATH12K_DP_RX_MAC+1;
	else if(type>=ATH12K_DP_RX_ERROR)
		id=7,kind=0,mac=type-ATH12K_DP_RX_ERROR+1;
	else return EINVAL;
	if(!ring->desc.cpu||!ring->local.cpu||!ring->remote.cpu||
		!ring->total||ring->total>0xffff||!ring->layout.words||ring->layout.words>255||
		(ring->desc.dma&7)||(ring->local.dma&3)||(ring->remote.dma&3)||
		(ring->desc.dma>>40)||(ring->local.dma>>40)||(ring->remote.dma>>40))return ERANGE;
	if(capacity<sizeof(packet))return EMSGSIZE;
	hp=ring->layout.destination?ring->remote.dma:ring->local.dma;
	tp=ring->layout.destination?ring->local.dma:ring->remote.dma;
	msi=kind==2?0:dp->msi;
	packet[0]=0xb|(mac<<8)|(id<<16)|(kind<<24);
	packet[1]=ring->desc.dma,packet[2]=ring->desc.dma>>32;
	packet[3]=ring->total|(ring->layout.words<<16)|(kind==1?BIT(25):0);
	packet[4]=hp,packet[5]=hp>>32,packet[6]=tp,packet[7]=tp>>32;
	packet[8]=msi,packet[9]=msi>>32,packet[10]=msi?dp->msi_data+dp->msi_base:0;
	packet[11]=kind==0?ring->layout.words|(32U<<16):25U<<16;
	packet[12]=kind==0?0:ring->count/8;
	for(unsigned i=0;i<ARRAY_SIZE(packet);i++)packet[i]=htole32(packet[i]);
	memcpy(data,packet,sizeof(packet));
	*length=sizeof(packet);
	return 0;
}

int ath12k_htt_rx_filter(const struct ath12k_dp*dp,unsigned mac,
	void*data,size_t capacity,size_t*length){
	uint32_t packet[17]={0};
	const struct ath12k_rx_layout*l;
	if(!dp||!dp->config||!data||!length)return EINVAL;
	*length=0;
	if(!dp->ready||!dp->htt_version)return ENOTCONN;
	if(mac>=dp->config->num_mac||!dp->config->rx_layout)return EINVAL;
	l=dp->config->rx_layout;
	if(!l->size||l->size>=dp->config->rx_buffer_size||dp->config->rx_buffer_size>65535||
		l->header>65535||l->mpdu<l->tag_bytes||l->mpdu-l->tag_bytes>65535||
		l->msdu<l->tag_bytes||l->msdu-l->tag_bytes>65535)return ERANGE;
	if(capacity<sizeof(packet))return EMSGSIZE;
	packet[0]=0xc|((mac+1)<<8)|BIT(26)|BIT(28);
	packet[1]=dp->config->rx_buffer_size;
	packet[4]=BIT(24),packet[5]=BIT(18)|BIT(21)|BIT(24);
	packet[6]=BIT(0)|BIT(2)|BIT(3);
	packet[7]=l->size|(l->header<<16);
	packet[8]=(l->mpdu-l->tag_bytes)<<16;
	packet[9]=l->msdu-l->tag_bytes;
	for(unsigned i=0;i<ARRAY_SIZE(packet);i++)packet[i]=htole32(packet[i]);
	memcpy(data,packet,sizeof(packet));
	*length=sizeof(packet);
	return 0;
}
