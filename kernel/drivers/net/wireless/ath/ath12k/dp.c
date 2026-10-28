/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include"pci.h"
#include"dp.h"

int ath12k_dp_free(struct ath12k_dp**owner,bool dma_stopped){
	struct ath12k_dp*dp;
	device*dev;
	int r;
	if(!owner)return EINVAL;
	if(!(dp=*owner))return 0;
	if(dp->published&&!dma_stopped)return EBUSY;
	dev=pci_dma_device(dp->ar->pdev);
	for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++)
		if((r=ath12k_ring_free(&dp->ring[i],dma_stopped)))return r;
	if((r=ath12k_packets_free(&dp->rx,dma_stopped)))return r;
	if((r=ath12k_packets_free(&dp->tx,dma_stopped)))return r;
	for(unsigned i=0;i<ARRAY_SIZE(dp->reorder);i++)
		if((r=ath12k_dma_free(dev,&dp->reorder[i])))return r;
	if(dp->banks)for(unsigned i=0;i<dp->num_banks;i++)
		if((r=ath12k_dma_free(dev,&dp->banks[i])))return r;
	if((r=dma_cleanup_failed_coherent(dev)))return r;
	free(dp->banks);
	free(dp->tx_owner);
	*owner=NULL;
	free(dp);
	return 0;
}

int ath12k_dp_reorder(struct ath12k_dp*dp,dma_addr_t*address){
	struct ath12k_dma_buf*b;
	uint32_t*words;
	int r;
	if(!dp||!address)return EINVAL;
	if(!dp->ready)return ENOTCONN;
	if(dp->num_reorder>=ARRAY_SIZE(dp->reorder))return ENOSPC;
	b=&dp->reorder[dp->num_reorder];
	if((r=ath12k_dma_alloc(pci_dma_device(dp->ar->pdev),b,128)))return r;
	/* Retain every published queue until endpoint DMA has stopped. */
	dp->num_reorder++;
	if((b->dma&127)||b->dma>>40)return ERANGE;
	words=b->cpu;
	words[0]=htole32(0xddbeef84),words[1]=htole32(16);
	words[2]=htole32(BIT(0)|BIT(1)|(3U<<5)|BIT(8)|BIT(27));
	__atomic_thread_fence(__ATOMIC_RELEASE);
	*address=b->dma;
	return 0;
}

int ath12k_dp_alloc(struct ath12k_pci*ar,struct ath12k_dp**owner){
	struct ath12k_dp*dp;
	device*dev;
	size_t bank_limit;
	int r,cleanup;
	if(!ar||!ar->pdev||!ar->hw||!owner)return EINVAL;
	if(*owner)return EBUSY;
	if(!ar->hw->dp)return ENOTSUP;
	dp=zalloc(sizeof(*dp));
	if(!dp)return ENOMEM;
	dp->ar=ar,dp->config=ar->hw->dp,*owner=dp;
	const struct ath12k_dp_config*c=dp->config;
	if(!c->num_tx||!c->num_reo||!c->num_mac||!c->num_error||!c->vdevs||!c->peers||
		c->num_tx>ATH12K_DP_MAX_TX||c->num_reo>ATH12K_DP_MAX_REO||
		c->num_mac>ATH12K_DP_MAX_PHY||c->num_error>ATH12K_DP_MAX_PHY||
		c->idle_rbm>15||c->rx_rbm>15||!c->command_header||
		c->command_header>=c->command_words){r=EINVAL;goto fail;}
	if((r=ath12k_dp_link_entries(c,&dp->link_entries)))goto fail;
	dev=pci_dma_device(ar->pdev);
	bank_limit=dma_max_coherent_size(dev)/128;
	if(!bank_limit){r=E2BIG;goto fail;}
	dp->bank_entries=MIN((size_t)dp->link_entries,bank_limit);
	dp->num_banks=(dp->link_entries+dp->bank_entries-1)/dp->bank_entries;
	if(dp->num_banks>16){r=E2BIG;goto fail;}
	dp->banks=zalloc(dp->num_banks*sizeof(*dp->banks));
	if(!dp->banks){r=ENOMEM;goto fail;}
	for(unsigned i=0,left=dp->link_entries;i<dp->num_banks;i++){
		unsigned entries=MIN(left,dp->bank_entries);
		struct ath12k_dma_buf*b=&dp->banks[i];
		if((r=ath12k_dma_alloc(dev,b,entries*128U)))goto fail;
		if((b->dma>>40)||(b->dma&127)||((uintptr_t)b->cpu&127)){r=ERANGE;goto fail;}
		left-=entries;
	}
	if((r=ath12k_packets_alloc(ar,c->rx_buffers,c->rx_buffer_size,&dp->rx)))goto fail;
	if((r=ath12k_packets_alloc(ar,c->tx_buffers,c->tx_buffer_size,&dp->tx)))goto fail;
	dp->tx_owner=zalloc(c->tx_buffers*sizeof(*dp->tx_owner));
	if(!dp->tx_owner){r=ENOMEM;goto fail;}
	for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++){
		struct ath12k_ring_layout layout;
		unsigned count;
		r=ath12k_dp_layout(c,i,&layout,&count);
		if(r==ENOENT)continue;
		if(r)goto fail;
		for(unsigned j=0;j<i;j++)if(dp->ring[j].ar&&dp->ring[j].layout.id==layout.id){
			r=EEXIST;
			goto fail;
		}
		if((r=ath12k_ring_alloc(ar,&dp->ring[i],&layout,count)))goto fail;
	}
	return 0;
fail:
	cleanup=ath12k_dp_free(owner,false);
	return cleanup?:r;
}

static int update(struct ath12k_dp*dp,uint32_t address,uint32_t clear,uint32_t set){
	uint32_t value;
	int r=ath12k_pci_read32(dp->ar,address,&value);
	if(r)return r;
	return ath12k_pci_write32(dp->ar,address,(value&~clear)|set);
}

static int setup_reo(struct ath12k_dp*dp){
	const struct ath12k_dp_config*c=dp->config;
	int r;
	/* Keep cookies as bounded software indices instead of hardware pointers. */
	if((r=update(dp,c->reo_base+c->reo_cookie,BIT(19)|BIT(20),0)))return r;
	if((r=update(dp,c->wbm_base+0x94,BIT(8),0)))return r;
	if((r=update(dp,c->wbm_base+0x90,BIT(0)|BIT(1)|BIT(3),0)))return r;
	if((r=update(dp,c->reo_base,0,BIT(2)|BIT(3))))return r;
	if((r=update(dp,c->reo_base+c->reo_misc,0x1fe0000,0)))return r;
	for(unsigned i=0;i<4;i++)
		if((r=ath12k_pci_write32(dp->ar,c->reo_base+c->reo_aging+i*4,i==3?40000:100000)))return r;
	if((r=ath12k_pci_write32(dp->ar,c->reo_base+0xc,0x43214321)))return r;
	return ath12k_pci_write32(dp->ar,c->reo_base+0x10,0x43214321);
}

static int seed_links(struct ath12k_dp*dp){
	struct ath12k_ring*ring=&dp->ring[ATH12K_DP_IDLE];
	int r;
	for(unsigned i=0;i<dp->link_entries-1;i++){
		uint32_t*desc;
		unsigned index;
		dma_addr_t address;
		if((r=ath12k_ring_get(ring,(void**)&desc,&index)))return r;
		address=dp->banks[i/dp->bank_entries].dma+(i%dp->bank_entries)*128U;
		desc[0]=htole32(address);
		desc[1]=htole32((address>>32)|(dp->config->idle_rbm<<8)|((i+1)<<12));
		if((r=ath12k_ring_advance(ring)))return r;
	}
	return 0;
}

int ath12k_dp_program(struct ath12k_dp*dp,uint64_t msi,unsigned data,unsigned base,unsigned count){
	unsigned irq=0;
	int r;
	if(!dp||!dp->ar||!msi||(msi>>40)||!count||count>8||base>16-count||
		data>UINT32_MAX-(base+count-1))return EINVAL;
	if(dp->ready)return dp->msi==msi&&dp->msi_data==data&&dp->msi_base==base&&
		dp->msi_count==count?0:EBUSY;
	if(dp->published)return EBUSY;
	dp->msi=msi,dp->msi_data=data,dp->msi_base=base,dp->msi_count=count;
	dp->published=true;
	if((r=setup_reo(dp)))return r;
	for(unsigned i=0;i<ATH12K_DP_RING_COUNT;i++){
		struct ath12k_ring*ring=&dp->ring[i];
		uint64_t address=0;
		unsigned message=0;
		if(!ring->ar)continue;
		if(ring->layout.firmware)r=ath12k_ring_program_shared(ring);
		else{
			if(ring->layout.destination)address=msi,message=data+base+irq++%count;
			r=ath12k_ring_program(ring,address,message);
		}
		if(r)return r;
	}
	struct ath12k_ring*command=&dp->ring[ATH12K_DP_COMMAND];
	for(unsigned i=0;i<command->count;i++)
		((uint32_t*)command->desc.cpu)[i*command->layout.words+dp->config->command_header]=htole32(i+1);
	if((r=seed_links(dp)))return r;
	dp->ready=true;
	return 0;
}
