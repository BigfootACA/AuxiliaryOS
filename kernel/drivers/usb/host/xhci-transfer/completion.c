/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI transfer-event validation, length accounting and timeout recovery
 */

#include"xhci-transfer.h"

#define XHCI_TRB_TRANSFER_LENGTH 0x1ffffU

static int ring_index(const xhci_ring*ring,dma_addr_t dma,unsigned*index){
	dma_addr_t offset;
	if(unlikely(!ring||!ring->trbs||!index||dma<ring->dma))RET(EINVAL);
	offset=dma-ring->dma;
	if(offset%sizeof(xhci_trb)||offset/sizeof(xhci_trb)>=ring->count)RET(EPROTO);
	*index=(unsigned)(offset/sizeof(xhci_trb));
	return 0;
}

static int td_event_actual(
	const xhci_ring*ring,dma_addr_t first,dma_addr_t last,
	const xhci_trb*event,size_t requested,size_t*actual
){
	dma_addr_t pointer;
	size_t transferred=0;
	size_t residual=event->status&0xffffffU;
	unsigned first_index;
	unsigned last_index;
	unsigned event_index;
	unsigned index;
	unsigned code=XHCI_TRB_CC(event->status);
	CHKRET(ring_index(ring,first,&first_index));
	CHKRET(ring_index(ring,last,&last_index));
	pointer=(dma_addr_t)event->parameter_lo|((dma_addr_t)event->parameter_hi<<32);
	CHKRET(ring_index(ring,pointer&~0xfULL,&event_index));
	index=first_index;
	for(unsigned visited=0;visited<ring->count;visited++){
		size_t length=ring->trbs[index].status&XHCI_TRB_TRANSFER_LENGTH;
		if(index==event_index){
			if(code==XHCI_COMP_STOPPED_SHORT)transferred=residual;
			else if(code!=XHCI_COMP_STOPPED_INVALID){
				if(residual>length||transferred>requested||length-residual>requested-transferred)RET(EPROTO);
				transferred+=length-residual;
			}
			*actual=MIN(transferred,requested);
			return 0;
		}
		if(transferred>requested||length>requested-transferred)RET(EPROTO);
		transferred+=length;
		if(index==last_index)break;
		index=index+1U<ring->count?index+1U:0;
	}
	RET(EPROTO);
}

int xhci_wait_td(
	xhci_controller*xhci,xhci_device*xdev,xhci_ring*ring,uint8_t dci,dma_addr_t first,dma_addr_t last,dma_addr_t expected,
	size_t requested,size_t*actual,bool*completed,usb_urb*urb,unsigned timeout_ms
){
	xhci_trb event={0};
	size_t transferred=0;
	int validation;
	int r=xhci_wait_transfer(xhci,xdev->slot_id,dci,expected,&event,urb,timeout_ms);
	bool seen=XHCI_TRB_GET_TYPE(event.control)==XHCI_TRB_TRANSFER_EVENT;
	if(completed)*completed=false;
	if(!seen){
		if(actual)*actual=0;
		return r;
	}
	validation=td_event_actual(ring,first,last,&event,requested,&transferred);
	if(validation!=0){
		xhci->running=false;
		if(actual)*actual=0;
		return validation;
	}
	if(completed)*completed=true;
	if(actual)*actual=transferred;
	return r;
}

bool xhci_recover_transfer(xhci_controller*xhci,xhci_device*xdev,uint8_t dci,unsigned stream_id,bool completed){
	if(completed)return true;
	if(xhci_abort_endpoint(xhci,xdev,dci,stream_id)==0)return true;
	/* Keep the DMA buffer allocated if the endpoint could not be stopped. */
	xhci->running=false;
	return false;
}
