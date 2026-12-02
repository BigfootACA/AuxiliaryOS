/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include<kernel/net/mac80211.h>
#include"rx.h"

void ath12k_rx_status(const struct ath12k_rx_info*info,struct ieee80211_rx_status*status){
	*status=(struct ieee80211_rx_status){.freq=info->frequency,
		.signal=((int)info->rssi-95)*100,.pn=info->pn,.keyidx=info->key,.tid=info->tid};
	if(!info->decrypted)return;
	status->flag=IEEE80211_RX_DECRYPTED|IEEE80211_RX_PN_VALID|
		IEEE80211_RX_IV_STRIPPED|IEEE80211_RX_MIC_STRIPPED|IEEE80211_RX_MMIC_STRIPPED;
	/* Group PN validation stays with mac80211, including null-queue RX. */
	if(!info->multicast)status->flag|=IEEE80211_RX_PN_VALIDATED;
	if(info->mic_error)
		status->flag|=IEEE80211_RX_MMIC_ERROR;
}

int ath12k_rx_mpdu(const struct ath12k_rx_info*info,void*data,size_t capacity,size_t*length){
	if(!info||!data||!length||!info->data)return EINVAL;
	*length=0;
	if(info->format>1||!info->first||!info->last)return ENOTSUP;
	/* TKIP (4) only ever protects group traffic; pairwise is CCMP (6). */
	bool tkip=info->cipher==4;
	if(info->decrypted&&((info->cipher!=6&&!(tkip&&info->multicast))||info->key>3||info->tid>16))
		return ENOTSUP;
	size_t fcs=info->format?0:4;
	if(info->length<24+fcs)return EMSGSIZE;
	size_t bytes=info->length-fcs;
	if(info->decrypted&&!info->format){
		unsigned fc=info->data[0]|info->data[1]<<8,type=fc&0xfc;
		if((type!=8&&type!=0x88)||(fc&0x0300)==0x0300||(fc&0x8000))return ENOTSUP;
		size_t header=type==0x88?26:24;
		/* After the 8 byte IV: CCMP leaves its MIC, TKIP its Michael MIC and ICV. */
		size_t trailer=tkip?12:8;
		if(bytes<header+8+trailer)return EMSGSIZE;
		if(bytes-8-trailer>capacity)return EMSGSIZE;
		memmove(data,info->data,header);
		memmove(data+header,info->data+header+8,bytes-header-8-trailer);
		bytes-=8+trailer;
	}else{
		if(bytes>capacity)return EMSGSIZE;
		memmove(data,info->data,bytes);
	}
	*length=bytes;
	return 0;
}

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

static uint16_t get16(const void*data){
	uint16_t value;
	memcpy(&value,data,2);
	return le16toh(value);
}

int ath12k_rx_observe(const struct ath12k_rx_layout*l,
	const void*data,size_t capacity,struct ath12k_rx_observation*out){
	if(!out)return EINVAL;
	*out=(struct ath12k_rx_observation){0};
	if(!l||!data)return EINVAL;
	if((l->tag_bytes!=4&&l->tag_bytes!=8)||l->msdu<l->tag_bytes||l->mpdu<l->tag_bytes||
		l->size>capacity||l->msdu>l->size||l->size-l->msdu<128||
		l->mpdu>l->size||l->size-l->mpdu<120||l->info2>116||l->info4>116)return EMSGSIZE;
	const void*msdu=data+l->msdu,*mpdu=data+l->mpdu;
	if(!(get32(msdu+124)&BIT(31)))return EAGAIN;
	if(((get32(msdu-l->tag_bytes)>>1)&511)!=197||
		((get32(mpdu-l->tag_bytes)>>1)&511)!=194)return EBADMSG;
	unsigned flags=get32(msdu+120),format=get32(msdu+76),msdu5=get16(msdu+42);
	*out=(struct ath12k_rx_observation){.flags=flags,.end=get32(msdu+124),
		.format=(format>>8)&3,.length=get32(msdu+72)&0x3fff,
		.tid=flags&BIT(6)?16:(get32(mpdu+l->info2)>>15)&15,.fc=get16(mpdu+56),
		.first=msdu5&BIT(12),.last=msdu5&BIT(13),.multicast=flags&BIT(2),
		.ip_csum_fail=flags&BIT(19),.l4_csum_fail=flags&BIT(18),.hw_ipv4=format&BIT(10)};
	unsigned pad=(msdu5>>10)&3,length=out->length,offset;
	if(pad>capacity-l->size||length>capacity-l->size-pad)return EMSGSIZE;
	const uint8_t*frame=data+l->size+pad;
	if(out->format==2){
		if(length<14)return EMSGSIZE;
		offset=12;
	}else if(out->format==3)offset=20;
	else{
		if(length<24)return EMSGSIZE;
		unsigned fc=get16(frame),type=fc&0xfc;
		if((type!=8&&type!=0x88)||(fc&0x0300)==0x0300||(fc&0x8000))return ENOTSUP;
		offset=type==0x88?32:30;
		if(fc&0x4000){
			unsigned info2=get32(mpdu+l->info2),info4=get32(mpdu+l->info4);
			if(!(info4&BIT(9))||((info2>>2)&15)!=6||((out->end>>10)&7))return ENOTSUP;
			if(!out->format)offset+=8;
		}
	}
	if(length<offset+2)return EMSGSIZE;
	if(out->format!=2&&memcmp(frame+offset-6,"\xaa\xaa\3\0\0\0",6))return ENOTSUP;
	out->protocol=frame[offset]<<8|frame[offset+1];
	if(out->protocol==0x800&&length>=offset+22&&(frame[offset+2]>>4)==4)
		out->ip_proto=frame[offset+11];
	return 0;
}

int ath12k_rx_decode(const struct ath12k_rx_layout*l,
	const void*data,size_t capacity,struct ath12k_rx_info*info){
	struct ath12k_rx_info decoded={0};
	uint32_t end,flags,mpdu2,mpdu4,phy;
	unsigned pad,channel,decrypt;
	const void*msdu,*mpdu;
	if(!l||!data||!info)return EINVAL;
	*info=(struct ath12k_rx_info){0};
	if((l->tag_bytes!=4&&l->tag_bytes!=8)||l->msdu<l->tag_bytes||l->mpdu<l->tag_bytes)
		return EINVAL;
	if(l->size>capacity||l->msdu>l->size||l->size-l->msdu<128||
		l->mpdu>l->size||l->size-l->mpdu<120||l->pn>112||
		l->info2>116||l->info4>116||l->info5>116||l->queue>116||
		l->queue_hi>116||l->peer_meta>116)return EMSGSIZE;
	msdu=data+l->msdu,mpdu=data+l->mpdu;
	end=get32(msdu+124);
	if(!(end&BIT(31)))return EAGAIN;
	if(((get32(msdu-l->tag_bytes)>>1)&511)!=197||
		((get32(mpdu-l->tag_bytes)>>1)&511)!=194)return EBADMSG;
	flags=get32(msdu+120);
	/* A Michael mismatch alone is kept for the countermeasures; bit 28 is TKIP MIC. */
	bool mic_error=flags&BIT(28);
	if(flags&ATH12K_RX_MSDU_ERRORS&~BIT(28))return EBADMSG;
	decrypt=(end>>10)&7;
	if(decrypt>1)return EBADMSG;
	unsigned msdu5=get16(msdu+42);
	pad=(msdu5>>10)&3;
	decoded.length=get32(msdu+72)&0x3fff;
	if(!decoded.length||pad>capacity-l->size||decoded.length>capacity-l->size-pad)return EMSGSIZE;
	decoded.data=data+l->size+pad;
	decoded.first=msdu5&BIT(12),decoded.last=msdu5&BIT(13);
	decoded.format=(get32(msdu+76)>>8)&3;
	mpdu2=get32(mpdu+l->info2),mpdu4=get32(mpdu+l->info4);
	decoded.cipher=mpdu4&BIT(9)?(mpdu2>>2)&15:7;
	decoded.tid=flags&BIT(6)?16:(mpdu2>>15)&15;
	decoded.encrypted=mpdu4&BIT(18);
	decoded.decrypted=decoded.encrypted&&(mpdu4&BIT(9))&&
		decoded.cipher!=7&&decoded.cipher<=11&&!decrypt;
	if(decoded.encrypted&&!decoded.decrypted&&
		(decoded.format||decoded.cipher!=7||decrypt!=1))return EBADMSG;
	decoded.key_octet=get32(mpdu+l->info5)&255;
	decoded.key=decoded.key_octet;
	decoded.pn=(uint64_t)get16(mpdu+l->pn+4)<<32|get32(mpdu+l->pn);
	uint32_t queue_hi=get32(mpdu+l->queue_hi);
	decoded.queue=(uint64_t)(queue_hi&255)<<32|get32(mpdu+l->queue);
	decoded.queue_number=(queue_hi>>8)&65535;
	decoded.peer=get16(mpdu+42),decoded.vdev=get32(mpdu+92)&255;
	decoded.peer_meta=get32(mpdu+l->peer_meta),decoded.pad=pad;
	decoded.frame_control=get16(mpdu+56),decoded.multicast=flags&BIT(2);
	memcpy(decoded.transmitter,mpdu+66,6);
	decoded.rssi=get32(msdu+88)&255;
	phy=get32(msdu+100),channel=phy&255;
	unsigned center=phy>>16;
	if(center>=5955&&center<=7115)decoded.frequency=center;
	else if(channel>=1&&channel<=13)decoded.frequency=2407+channel*5;
	else if(channel==14)decoded.frequency=2484;
	else if(channel>=36&&channel<=177)decoded.frequency=5000+channel*5;
	if(mic_error&&(!decoded.decrypted||decoded.cipher!=4||!decoded.multicast))
		return EBADMSG;
	decoded.mic_error=mic_error;
	*info=decoded;
	return 0;
}
