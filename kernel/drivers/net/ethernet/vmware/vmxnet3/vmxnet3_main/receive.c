/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * VMXNET3 receive completion and descriptor publication.
 */

#include "vmxnet3-main-private.h"

static void vmxnet3_publish_rx_locked(vmxnet3_adapter*a,unsigned ring){
	unsigned index=a->rx_prod[ring];
	vmxnet3_rx_desc*desc=&a->rx_ring[ring][index];
	uint32_t value=VMXNET3_BUFFER_SIZE|(ring?VMXNET3_RXD_BTYPE_BODY:0)|(a->rx_gen[ring]?VMXNET3_RXD_GEN:0);
	dma_sync_single_for_cpu(a->dma_dev,a->rx_ring_dma[ring]+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	desc->flags=vmxnet3_le32(value);
	desc->reserved=0;
	dma_sync_single_for_device(a->dma_dev,a->rx_ring_dma[ring]+index*sizeof(*desc),sizeof(*desc),DMA_BIDIRECTIONAL);
	a->rx_prod[ring]++;
	if(a->rx_prod[ring]==VMXNET3_RING_SIZE){
		a->rx_prod[ring]=0;
		a->rx_gen[ring]^=1U;
	}
	mem_barrier();
	vmxnet3_write0(a,ring?VMXNET3_REG_RXPROD2:VMXNET3_REG_RXPROD,a->rx_prod[ring]);
}

void vmxnet3_rx_process(vmxnet3_adapter*a){
	for(unsigned budget=0;budget<VMXNET3_RX_COMP_RING_SIZE;budget++){
		vmxnet3_rx_comp_desc*comp;
		uint32_t index_word,length_word,flags_word;
		unsigned descriptor,ring;
		size_t length,delivery_length=0;
		bool delivery=false,error=false,eop,sop,valid;
		uintn_t irq_flags=spinlock_lock_irqsave(&a->ring_lock);
		if(!__atomic_load_n(&a->running,__ATOMIC_ACQUIRE)){
			spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
			break;
		}
		comp=&a->rx_comp_ring[a->rx_comp_next];
		dma_sync_single_for_cpu(
			a->dma_dev,a->rx_comp_ring_dma+a->rx_comp_next*sizeof(*comp),
			sizeof(*comp),DMA_BIDIRECTIONAL
		);
		flags_word=vmxnet3_le32(comp->flags);
		if(!!(flags_word&VMXNET3_RCD_GEN)!=!!a->rx_comp_gen){
			spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
			break;
		}
		index_word=vmxnet3_le32(comp->index);
		length_word=vmxnet3_le32(comp->length);
		descriptor=index_word&VMXNET3_RCD_INDEX_MASK;
		ring=(index_word>>VMXNET3_RCD_RQID_SHIFT)&VMXNET3_RCD_RQID_MASK;
		sop=!!(index_word&VMXNET3_RCD_SOP);
		eop=!!(index_word&VMXNET3_RCD_EOP);
		length=length_word&VMXNET3_RCD_LEN_MASK;
		valid=ring<2&&descriptor<VMXNET3_RING_SIZE&&length&&length<=VMXNET3_BUFFER_SIZE;
		a->rx_comp_next++;
		if(a->rx_comp_next==VMXNET3_RX_COMP_RING_SIZE){
			a->rx_comp_next=0;
			a->rx_comp_gen^=1U;
		}
		if(sop){
			if(a->rx_assembling)error=true;
			a->rx_assembling=true;
			a->rx_bad=false;
			a->rx_frame_length=0;
			if(ring!=0)a->rx_bad=true;
		}else if(!a->rx_assembling){
			a->rx_assembling=true;
			a->rx_bad=true;
			a->rx_frame_length=0;
		}
		if(!valid)a->rx_bad=true;
		if(valid){
			uint8_t*buffer=a->rx_buffers[ring]+descriptor*VMXNET3_BUFFER_SIZE;
			dma_addr_t buffer_dma=a->rx_buffers_dma[ring]+descriptor*VMXNET3_BUFFER_SIZE;
			dma_sync_single_for_cpu(a->dma_dev,buffer_dma,VMXNET3_BUFFER_SIZE,DMA_FROM_DEVICE);
			if(a->rx_frame_length+length>sizeof(a->rx_frame)||a->rx_frame_length+length>(size_t)a->netdev->mtu+ETH_HLEN)
				a->rx_bad=true;
			else if(!a->rx_bad){
				memcpy(a->rx_frame+a->rx_frame_length,buffer,length);
				a->rx_frame_length+=length;
			}
			dma_sync_single_for_device(a->dma_dev,buffer_dma,VMXNET3_BUFFER_SIZE,DMA_FROM_DEVICE);
			vmxnet3_publish_rx_locked(a,ring);
		}
		if(eop){
			if(length_word&VMXNET3_RCD_ERR)a->rx_bad=true;
			if(!a->rx_assembling||a->rx_bad||a->rx_frame_length<ETH_HLEN||a->rx_frame_length>a->netdev->mtu+ETH_HLEN)error=true;
			else{
				delivery=true;
				delivery_length=a->rx_frame_length;
			}
			a->rx_assembling=false;
			a->rx_bad=false;
			a->rx_frame_length=0;
		}
		spinlock_unlock_irqrestore(&a->ring_lock,irq_flags);
		if(error)vmxnet3_stat_error(a,true);
		if(delivery)(void)ethernet_receive(a->netdev,a->rx_frame,delivery_length);
	}
}
