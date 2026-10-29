/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"tx.h"

int ath12k_tx_descriptor(struct ath12k_packet*p,unsigned capacity,
	const struct ath12k_tx_request*q,unsigned rbm,const void*data,size_t length,
	void*descriptor,size_t descriptor_capacity){
	uint32_t command[8]={0},extension[18]={0};
	unsigned cipher,flags;
	dma_addr_t payload;
	if(!p||!p->cpu||!q||!data||!descriptor||rbm>15||q->bank>63||q->vdev>255||
		q->pdev>3||q->lmac>3||q->ast>0xfffff||q->hash>15||q->tid>16||
		q->cipher>11||q->encap>ATH12K_TX_ETHERNET||!p->cookie||p->cookie>0xfffff)return EINVAL;
	if(descriptor_capacity<sizeof(command)||capacity<ATH12K_TX_PREFIX||
		length>capacity-ATH12K_TX_PREFIX||length>65535||length<(q->encap==ATH12K_TX_ETHERNET?14U:24U))return EMSGSIZE;
	if((p->dma&7)||(p->dma>>40)||capacity-1>((1ULL<<40)-1)-p->dma)return ERANGE;
	cipher=q->cipher;
	payload=p->dma+ATH12K_TX_PREFIX;
	if(q->encap==ATH12K_TX_RAW){
		extension[6]=htole32(payload);
		extension[7]=htole32((payload>>32)|BIT(8)|(cipher<<11)|((unsigned)length<<16));
	}
	flags=1|(q->vdev<<3)|(q->pdev<<11);
	dma_addr_t address=q->encap==ATH12K_TX_RAW?p->dma:payload;
	command[0]=address,command[1]=(address>>32)|(rbm<<8)|(p->cookie<<12);
	command[2]=(q->encap==ATH12K_TX_RAW?BIT(1):0)|(q->bank<<2),command[3]=flags<<16;
	command[4]=q->encap==ATH12K_TX_RAW?sizeof(extension):length;
	command[5]=BIT(0)|((q->tid&15U)<<4)|(q->lmac<<9)|(q->vdev<<24);
	command[6]=q->ast|(q->hash<<20)|(q->lookup_override?BIT(24):0);
	for(unsigned i=0;i<ARRAY_SIZE(command);i++)command[i]=htole32(command[i]);
	memset(p->cpu,0,ATH12K_TX_PREFIX);
	memcpy(p->cpu,extension,sizeof(extension));
	memcpy(p->cpu+ATH12K_TX_PREFIX,data,length);
	memcpy(descriptor,command,sizeof(command));
	return 0;
}

int ath12k_tx_completion(const void*data,size_t length,struct ath12k_tx_result*result){
	uint32_t words[8];
	unsigned flags;
	if(!data||!result||length<sizeof(words))return EBADMSG;
	*result=(struct ath12k_tx_result){0};
	memcpy(words,data,sizeof(words));
	for(unsigned i=0;i<ARRAY_SIZE(words);i++)words[i]=le32toh(words[i]);
	flags=words[2];
	if(flags&(BIT(30)|BIT(31)))return EBADMSG;
	if((flags&7)!=ATH12K_TX_TQM&&(flags&7)!=ATH12K_TX_FIRMWARE)return ENOTSUP;
	result->dma=(uint64_t)(words[1]&255)<<32|words[0];
	result->cookie=words[1]>>12,result->module=flags&7,result->reason=(flags>>13)&15;
	if(!result->cookie)return EBADMSG;
	return 0;
}

const char*ath12k_tx_status_name(unsigned module,unsigned reason){
	static const char*const tqm[]={
		"FRAME_ACKED","CMD_REMOVE_MPDU","CMD_REMOVE_TX","CMD_REMOVE_NOTX",
		"CMD_REMOVE_AGED_FRAMES","CMD_REMOVE_REASON1","CMD_REMOVE_REASON2",
		"CMD_REMOVE_REASON3","CMD_DISABLE_QUEUE","CMD_TILL_NONMATCHING",
		"DROP_THRESHOLD","DROP_LINK_DESC_UNAVAIL","DROP_OR_INVALID_MSDU",
		"MULTICAST_DROP","VDEV_MISMATCH_DROP",
	};
	static const char*const firmware[]={"OK","DROP","TTL","REINJ","INSPECT","MEC_NOTIFY","VDEVID_MISMATCH"};
	if(module==ATH12K_TX_TQM&&reason<ARRAY_SIZE(tqm))return tqm[reason];
	if(module==ATH12K_TX_FIRMWARE&&reason<ARRAY_SIZE(firmware))return firmware[reason];
	return "UNKNOWN";
}
