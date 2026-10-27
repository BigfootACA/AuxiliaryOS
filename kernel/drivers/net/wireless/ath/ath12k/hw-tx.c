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
	uint32_t metadata[8]={htole32(BIT(31)|BIT(8))};
	bool htt;
	unsigned cipher,offset,bytes,flags;
	dma_addr_t payload;
	if(!p||!p->cpu||!q||!data||!descriptor||rbm>15||q->bank>63||q->vdev>255||
		q->pdev>3||q->lmac>3||q->ast>0xfffff||q->hash>15||q->tid>15||
		(q->raw&&q->cipher>11)||!p->cookie||p->cookie>0xfffff)return EINVAL;
	if(descriptor_capacity<sizeof(command)||capacity<ATH12K_TX_PREFIX||
		length>capacity-ATH12K_TX_PREFIX||length>65535||length<(q->raw?24U:14U))return EMSGSIZE;
	if((p->dma&7)||(p->dma>>40)||capacity-1>((1ULL<<40)-1)-p->dma)return ERANGE;
	htt=q->raw&&q->cipher==7,cipher=q->raw?q->cipher:7;
	offset=htt?sizeof(metadata):0,bytes=offset+sizeof(extension);
	payload=p->dma+ATH12K_TX_PREFIX;
	extension[6]=htole32(payload);
	extension[7]=htole32((payload>>32)|BIT(8)|((q->raw?0U:2U)<<9)|(cipher<<11)|((unsigned)length<<16));
	flags=1|(q->vdev<<3)|(q->pdev<<11)|(htt?BIT(2):0);
	command[0]=p->dma,command[1]=(p->dma>>32)|(rbm<<8)|(p->cookie<<12);
	command[2]=BIT(1)|(q->bank<<2),command[3]=flags<<16;
	command[4]=bytes|(q->raw?BIT(21):0);
	command[5]=BIT(0)|(q->tid<<4)|(q->lmac<<9)|(q->vdev<<24);
	command[6]=q->ast|(q->hash<<20)|(q->lookup_override?BIT(24):0);
	for(unsigned i=0;i<ARRAY_SIZE(command);i++)command[i]=htole32(command[i]);
	memset(p->cpu,0,ATH12K_TX_PREFIX);
	if(htt)memcpy(p->cpu,metadata,sizeof(metadata));
	memcpy(p->cpu+offset,extension,sizeof(extension));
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
	if((flags&7)!=0&&(flags&7)!=3)return ENOTSUP;
	result->dma=(uint64_t)(words[1]&255)<<32|words[0];
	result->cookie=words[1]>>12,result->module=flags&7,result->reason=(flags>>13)&15;
	if(!result->cookie)return EBADMSG;
	return 0;
}
