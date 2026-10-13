/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI transfer bounce buffers and boundary-limited TRB sizing
 */

#include"xhci-transfer.h"

int xhci_bounce_map(xhci_controller*xhci,usb_urb*urb,bool in,xhci_bounce*bounce){
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	bounce->cpu=dma_alloc_coherent(xhci->dev,bounce->length,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(
		(xhci->force_32bit_dma||!(xhci->hcc_params&BIT(0)))&&
		(bounce->dma>UINT32_MAX||bounce->length-1U>UINT32_MAX-bounce->dma)
	){
		dma_free_coherent(xhci->dev,bounce->length,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	if(!in)memcpy(bounce->cpu,urb->transfer_buffer,bounce->length);
	dma_sync_single_for_device(xhci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void xhci_bounce_unmap(xhci_controller*xhci,usb_urb*urb,xhci_bounce*bounce,bool success){
	if(!bounce->cpu)return;
	dma_sync_single_for_cpu(xhci->dev,bounce->dma,bounce->length,bounce->direction);
	if(success&&bounce->direction==DMA_FROM_DEVICE&&urb->actual_length)
		memcpy(urb->transfer_buffer,bounce->cpu,MIN(urb->actual_length,bounce->length));
	dma_free_coherent(xhci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

size_t xhci_trb_chunk(dma_addr_t dma,size_t remaining){
	size_t boundary=0x10000U-(size_t)(dma&0xffffU);
	return MIN(remaining,MIN(boundary,(size_t)0x10000U));
}

unsigned xhci_trb_count(dma_addr_t dma,size_t length){
	unsigned count=0;
	while(length){
		size_t chunk=xhci_trb_chunk(dma,length);
		if(++count>=XHCI_TRBS_PER_RING)return count;
		dma+=chunk;
		length-=chunk;
	}
	return count;
}
