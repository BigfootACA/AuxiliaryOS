/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI transfer bounce buffers and boundary-limited TRB sizing
 */

#include"xhci-transfer.h"

int xhci_bounce_map(xhci_controller*xhci,usb_urb*urb,bool in,xhci_bounce*bounce){
	xhci_device*xdev=urb->dev?urb->dev->hcd_data:NULL;
	xhci_endpoint*ep=NULL;
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	/* transfer_lock serializes these recurring small requests. Keeping their
	 * DMA page until endpoint retirement avoids allocating physical pages on
	 * every HID report or Hub port-status poll, including between EFI map calls. */
	if(xdev&&bounce->length<=PAGE_SIZE){
		unsigned dci=urb->type==USB_TRANSFER_CONTROL?1:
			(urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK)*2U+!!(urb->endpoint_address&USB_DIR_IN);
		if(dci<XHCI_MAX_ENDPOINT_CONTEXTS&&(urb->type==USB_TRANSFER_CONTROL||urb->type==USB_TRANSFER_INTERRUPT))
			ep=&xdev->endpoints[dci];
	}
	size_t allocation=ep?PAGE_SIZE:bounce->length;
	if(ep&&ep->bounce_cpu){
		bounce->cpu=ep->bounce_cpu;
		bounce->dma=ep->bounce_dma;
		bounce->endpoint_owned=true;
	}else bounce->cpu=dma_alloc_coherent(xhci->dev,allocation,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(
		(xhci->force_32bit_dma||!(xhci->hcc_params&BIT(0)))&&
		(bounce->dma>UINT32_MAX||allocation-1U>UINT32_MAX-bounce->dma)
	){
		if(!bounce->endpoint_owned)dma_free_coherent(xhci->dev,allocation,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	if(ep&&!bounce->endpoint_owned){
		ep->bounce_cpu=bounce->cpu;
		ep->bounce_dma=bounce->dma;
		bounce->endpoint_owned=true;
	}
	if(in)memzero(bounce->cpu,bounce->length);
	else memcpy(bounce->cpu,urb->transfer_buffer,bounce->length);
	dma_sync_single_for_device(xhci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void xhci_bounce_unmap(xhci_controller*xhci,usb_urb*urb,xhci_bounce*bounce,bool success){
	if(!bounce->cpu)return;
	dma_sync_single_for_cpu(xhci->dev,bounce->dma,bounce->length,bounce->direction);
	if(success&&bounce->direction==DMA_FROM_DEVICE&&urb->actual_length)
		memcpy(urb->transfer_buffer,bounce->cpu,MIN(urb->actual_length,bounce->length));
	if(!bounce->endpoint_owned)dma_free_coherent(xhci->dev,bounce->length,bounce->cpu,bounce->dma);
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
