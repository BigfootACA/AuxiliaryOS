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

int ath12k_htt_peer_event(const void*data,size_t length,struct ath12k_peer_map*peer){
	uint32_t words[4]={0};
	struct ath12k_peer_map p={0};
	unsigned type;
	if(!data||!peer||length<4)return EBADMSG;
	memcpy(words,data,MIN(length,sizeof(words)));
	for(unsigned i=0;i<ARRAY_SIZE(words);i++)words[i]=le32toh(words[i]);
	type=words[0]&255;
	if(type!=3&&type!=4&&type!=0x1e&&type!=0x1f&&type!=0x2b)return ENOENT;
	if(length<(type==4||type==0x1f?4U:type==3?12U:16U))return EBADMSG;
	p.vdev=(words[0]>>8)&255,p.id=words[0]>>16;
	p.mapped=type!=4&&type!=0x1f;
	if(p.mapped){
		for(unsigned i=0;i<4;i++)p.address[i]=words[1]>>(i*8);
		p.address[4]=words[2],p.address[5]=words[2]>>8;
		if(type==0x2b)p.ast=words[3]&65535,p.hash=words[3]>>16;
		else if(type==0x1e)p.ast=words[2]>>16,p.hash=words[3]&65535;
		if((p.address[0]&1)||!memcmp(p.address,(uint8_t[6]){0},6))return EBADMSG;
	}
	*peer=p;
	return 0;
}

int ath12k_htt_sring_request(unsigned pdev,uint64_t cookie,
	void*data,size_t capacity,size_t*length){
	return ath12k_htt_stats_request(pdev,15,cookie,data,capacity,length);
}

int ath12k_htt_stats_request(unsigned pdev,unsigned type,uint64_t cookie,
	void*data,size_t capacity,size_t*length){
	uint32_t packet[8]={0};
	if(!data||!length)return EINVAL;
	*length=0;
	if(pdev>=8||!cookie||(type!=2&&type!=15&&type!=41))return EINVAL;
	if(capacity<sizeof(packet))return EMSGSIZE;
	packet[0]=htole32(0x10|(BIT(pdev)<<8)|(type<<16));
	packet[6]=htole32(cookie),packet[7]=htole32(cookie>>32);
	memcpy(data,packet,sizeof(packet));
	*length=sizeof(packet);
	return 0;
}

static uint32_t stats_word(const void*data,size_t offset){
	uint32_t value;
	memcpy(&value,(const uint8_t*)data+offset,4);
	return le32toh(value);
}

int ath12k_htt_stats_event(struct ath12k_htt_stats*s,const void*data,size_t length,
	void(*receive)(void*context,unsigned tag,const void*data,size_t length),void*context){
	const uint8_t*bytes=data;
	unsigned info,status,records=0;
	size_t payload;
	if(!s||!data)return EINVAL;
	if(!s->pending)return ENOENT;
	if(length<12)return EBADMSG;
	if((stats_word(data,0)&255)!=0x1c)return EPROTO;
	if((stats_word(data,4)|((uint64_t)stats_word(data,8)<<32))!=s->cookie)return ENOENT;
	if(length<16)return EBADMSG;
	info=stats_word(data,12),status=(info>>8)&7,payload=info>>16;
	if((info&255)!=(s->type?:15))return EPROTO;
	if(status>3||payload!=length-16)return EBADMSG;
	if(s->messages>=ATH12K_HTT_STATS_MAX_MESSAGES||length>ATH12K_HTT_STATS_MAX_BYTES||
		s->bytes>ATH12K_HTT_STATS_MAX_BYTES-length)return EOVERFLOW;
	/* Validate the entire segment before publishing any cursor fields. */
	for(size_t offset=16;offset<length;){
		if(length-offset<4)return EBADMSG;
		uint32_t header=stats_word(bytes,offset);
		unsigned tag=header&0xfff,n=(header>>12)&0xfff;
		offset+=4;
		if(n>length-offset||(tag==27&&n<36)||(tag==28&&n<320)||(tag==132&&n<20))return EBADMSG;
		bool errors=tag==29||tag==30||tag==77||tag==78;
		if(errors&&(n%4||n>64))return EBADMSG;
		if((tag==27||tag==28||tag==132||errors)&&status<2)records++;
		offset+=n;
	}
	s->messages++,s->bytes+=length,s->records+=records;
	s->status=MAX(s->status,status),s->done=!!(info&BIT(11)),s->pending=!s->done;
	if(s->status>=2||!receive)return 0;
	for(size_t offset=16;offset<length;){
		uint32_t header=stats_word(bytes,offset);
		unsigned tag=header&0xfff,n=(header>>12)&0xfff;
		offset+=4;
		receive(context,tag,bytes+offset,n);
		offset+=n;
	}
	return 0;
}

struct sring_visit{
	void(*receive)(void*context,const struct ath12k_htt_sring*ring);
	void*context;
};

static void sring_record(void*context,unsigned tag,const void*data,size_t length){
	struct sring_visit*v=context;
	(void)length;
	if(tag!=27||!v->receive)return;
	struct ath12k_htt_sring ring={.identity=stats_word(data,0),
		.base=stats_word(data,4)|((uint64_t)stats_word(data,8)<<32),
		.size=stats_word(data,12),.entry_size=stats_word(data,16),
		.available=stats_word(data,20),.head_tail=stats_word(data,24),
		.empty_full=stats_word(data,28),.prefetch_tail=stats_word(data,32)};
	v->receive(v->context,&ring);
}

int ath12k_htt_sring_event(struct ath12k_htt_stats*s,const void*data,size_t length,
	void(*receive)(void*context,const struct ath12k_htt_sring*ring),void*context){
	struct sring_visit v={receive,context};
	return ath12k_htt_stats_event(s,data,length,sring_record,&v);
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
	else if(type>=ATH12K_DP_MON_STATUS&&type<ATH12K_DP_RX_MAC)
		id=1,kind=1,mac=type-ATH12K_DP_MON_STATUS+1;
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
	msi=type>=ATH12K_DP_MON_STATUS&&type<ATH12K_DP_RX_MAC?dp->msi:0;
	packet[0]=0xb|(mac<<8)|(id<<16)|(kind<<24);
	packet[1]=ring->desc.dma,packet[2]=ring->desc.dma>>32;
	packet[3]=ring->total|(ring->layout.words<<16)|(kind==1?BIT(25):0);
	packet[4]=hp,packet[5]=hp>>32,packet[6]=tp,packet[7]=tp>>32;
	packet[8]=msi,packet[9]=msi>>32,packet[10]=msi?dp->msi_data+dp->msi_base:0;
	packet[11]=kind==0?ring->layout.words|(32U<<16):(62U<<16)|(id==1?ring->layout.words:0);
	packet[12]=kind==0?0:ring->total/8;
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
