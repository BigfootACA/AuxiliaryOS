/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI endpoint stop, dequeue recovery and reset handling
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb.h>
#include"xhci.h"

static uint8_t endpoint_dci(uint8_t address){
	uint8_t number=address&USB_ENDPOINT_NUMBER_MASK;
	return number?(uint8_t)(number*2U+!!(address&USB_DIR_IN)):1;
}

void xhci_clear_endpoint_state(xhci_controller*xhci,xhci_endpoint*ep){
	if(unlikely(!xhci||!ep))return;
	if(ep->host_endpoint)ep->host_endpoint->streams=0;
	xhci_free_stream_info(xhci,ep->stream_info);
	ep->stream_info=NULL;
	xhci_ring_free(xhci,&ep->ring);
	if(ep->bounce_cpu)dma_free_coherent(xhci->dev,PAGE_SIZE,ep->bounce_cpu,ep->bounce_dma);
	ep->bounce_cpu=NULL;
	ep->bounce_dma=0;
	ep->host_endpoint=NULL;
	ep->dci=0;
	ep->address=0;
	ep->type=0;
	ep->max_burst=0;
	ep->mult=0;
	ep->interval=0;
	ep->max_packet=0;
	ep->max_esit_payload=0;
	ep->configured=false;
}

void xhci_reinitialize_ring(xhci_controller*xhci,xhci_ring*ring){
	xhci_trb*link;
	size_t allocation_size=xhci->trb_overfetch?2U*PAGE_SIZE:PAGE_SIZE;
	memzero(ring->trbs,allocation_size);
	ring->enqueue=0;
	ring->dequeue=0;
	ring->cycle=1;
	link=&ring->trbs[XHCI_TRBS_PER_RING-1];
	link->parameter_lo=(uint32_t)ring->dma;
	link->parameter_hi=(uint32_t)(ring->dma>>32);
	link->control=XHCI_TRB_TYPE(XHCI_TRB_LINK)|XHCI_TRB_TOGGLE|XHCI_TRB_CYCLE;
	dma_sync_single_for_device(xhci->dev,ring->dma,allocation_size,DMA_TO_DEVICE);
}

static int xhci_set_dequeue(xhci_controller*xhci,xhci_device*xdev,xhci_endpoint*ep,xhci_ring*ring,unsigned stream_id){
	uint64_t dequeue=ring->dma|ring->cycle;
	uint32_t status=0;
	if(ep->stream_info){
		if(!stream_id||stream_id>=ep->stream_info->stream_count)RET(EINVAL);
		dequeue|=XHCI_STREAM_CONTEXT_PRIMARY;
		status=stream_id<<16;
	}
	return xhci_command(
		xhci,dequeue,status,XHCI_TRB_TYPE(XHCI_TRB_SET_DEQUEUE)|((uint32_t)ep->dci<<16)|((uint32_t)xdev->slot_id<<24),NULL
	);
}

int xhci_abort_endpoint(xhci_controller*xhci,xhci_device*xdev,uint8_t dci,unsigned stream_id){
	xhci_endpoint*ep;
	xhci_ring*ring;
	int r;
	if(unlikely(!xhci||!xdev||!dci||dci>=XHCI_MAX_ENDPOINT_CONTEXTS))RET(EINVAL);
	ep=&xdev->endpoints[dci];
	if(!ep->configured)return 0;
	if(ep->stream_info){
		if(!stream_id||stream_id>=ep->stream_info->stream_count)RET(EINVAL);
		ring=&ep->stream_info->rings[stream_id];
	}else ring=&ep->ring;
	if(!ring->trbs)return 0;
	r=xhci_command(
		xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_STOP_ENDPOINT)|((uint32_t)dci<<16)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if(r)return r;
	xhci_reinitialize_ring(xhci,ring);
	r=xhci_set_dequeue(xhci,xdev,ep,ring,stream_id);
	/* Stop Endpoint completion guarantees DMA is quiescent even if the
	 * dequeue command fails. Quarantine the controller in that case. */
	if(r||xhci_discard_endpoint_events(xhci,xdev->slot_id,dci)!=0)xhci->running=false;
	return 0;
}

int xhci_reset_endpoint(xhci_controller*xhci,xhci_device*xdev,uint8_t address){
	xhci_endpoint*ep;
	uint8_t dci=endpoint_dci(address);
	int r;
	if(unlikely(!xhci||!xdev||dci<=1||dci>=XHCI_MAX_ENDPOINT_CONTEXTS))RET(EINVAL);
	ep=&xdev->endpoints[dci];
	if(!ep->configured)return 0;
	r=xhci_command(
		xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_RESET_ENDPOINT)|((uint32_t)dci<<16)|((uint32_t)xdev->slot_id<<24),NULL
	);
	if(r)return r;
	if(ep->stream_info)for(unsigned i=1;i<ep->stream_info->stream_count;i++){
		xhci_ring*ring=&ep->stream_info->rings[i];
		xhci_reinitialize_ring(xhci,ring);
		if((r=xhci_set_dequeue(xhci,xdev,ep,ring,i))!=0)break;
	}else{
		xhci_reinitialize_ring(xhci,&ep->ring);
		r=xhci_set_dequeue(xhci,xdev,ep,&ep->ring,0);
	}
	if(!r)r=xhci_discard_endpoint_events(xhci,xdev->slot_id,dci);
	if(r)xhci->running=false;
	return r;
}
