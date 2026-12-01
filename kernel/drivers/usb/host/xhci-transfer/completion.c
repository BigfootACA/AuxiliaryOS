/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * xHCI transfer-event validation, length accounting and timeout recovery
 */

#include"xhci-transfer.h"
#include <kernel/core/log.h>

#define XHCI_TRB_TRANSFER_LENGTH 0x1ffffU

static bool xhci_trace_td_trb(const xhci_ring *ring, dma_addr_t dma, xhci_trb *trb)
{
	dma_addr_t offset;

	if (!ring || !ring->trbs || dma < ring->dma)
		return false;
	offset = dma - ring->dma;
	if (offset % sizeof(*trb) || offset / sizeof(*trb) >= ring->count)
		return false;
	*trb = ring->trbs[offset / sizeof(*trb)];
	return true;
}

static void xhci_trace_transfer_failure(xhci_controller *xhci,
	const xhci_device *xdev, const xhci_ring *ring,
	uint8_t dci, dma_addr_t first, dma_addr_t last, dma_addr_t expected,
	const xhci_trb *event, size_t requested, size_t actual, const usb_urb *urb,
	const char *stage, int wait_error, int validation, bool completed)
{
	xhci_trb first_trb = { 0 }, last_trb = { 0 }, pointed_trb = { 0 };
	dma_addr_t pointer = 0;
	uint64_t setup = 0;
	unsigned int trbs;
	int saved_errno = errno;

	if (!wait_error && !validation)
		goto out;
	if (!xhci)
		goto out;
	dev_warn(xhci->dev, "xHCI transfer failed at %s: %s",
		 stage, strerror(wait_error ? wait_error : validation));
	if (!xhci_failure_trace_allowed(XHCI_TRACE_ADDRESS))
		goto out;
	if (event)
		pointer = (dma_addr_t)event->parameter_lo | ((dma_addr_t)event->parameter_hi << 32);
	trbs = xhci_trace_td_trb(ring, first, &first_trb) |
		(xhci_trace_td_trb(ring, last, &last_trb) << 1);
	if (event)
		trbs |= xhci_trace_td_trb(ring, pointer & ~0xfULL, &pointed_trb) << 2;
	if (urb && urb->type == USB_TRANSFER_CONTROL)
		memcpy(&setup, &urb->setup_packet, sizeof(urb->setup_packet));
	log_debug("xHCI transfer failure stage=%s wait=%d validation=%d bus=%d"
		 " slot=%u dci=%u run=%u requested=%zu actual=%zu completed=%u"
		 " first=%#" FMT_H64 " last=%#" FMT_H64 " expected=%#" FMT_H64
		 " ring=%#" FMT_H64 " count=%u producer=%u cycle=%u"
		 " urb=%u endpoint=%#x setup=%#" FMT_H64 " valid=%u"
		 " event=%#x/%#x/%#x/%#x cc=%u residual=%u trbs=%#x"
		 " first-raw=%#x/%#x/%#x/%#x last-raw=%#x/%#x/%#x/%#x"
		 " pointed-raw=%#x/%#x/%#x/%#x",
		 stage, wait_error, validation, xhci->hcd.bus.busnum,
		 xdev->slot_id, dci, xhci->running, requested, actual, completed,
		 first, last, expected, ring ? ring->dma : 0, ring ? ring->count : 0,
		 ring ? ring->enqueue : 0, ring ? ring->cycle : 0,
		 urb ? urb->type : 0, urb ? urb->endpoint_address : 0, setup, !!event,
		 event ? event->parameter_lo : 0, event ? event->parameter_hi : 0,
		 event ? event->status : 0, event ? event->control : 0,
		 event ? XHCI_TRB_CC(event->status) : 0,
		 event ? event->status & 0xffffffU : 0, trbs,
		 first_trb.parameter_lo, first_trb.parameter_hi,
		 first_trb.status, first_trb.control,
		 last_trb.parameter_lo, last_trb.parameter_hi, last_trb.status, last_trb.control,
		 pointed_trb.parameter_lo, pointed_trb.parameter_hi,
		 pointed_trb.status, pointed_trb.control);
out:
	errno = saved_errno;
}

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
			/* A stalled status stage has no data length to account. */
			if (code == XHCI_COMP_STALL && index == last_index &&
			    !(event->control & BIT(2)) && !(pointer & 0xfU) &&
			    XHCI_TRB_GET_TYPE(ring->trbs[index].control) == XHCI_TRB_STATUS) {
				*actual = 0;
				return 0;
			}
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
	int r=xhci_wait_transfer(xhci,xdev->slot_id,dci,expected,ring,first,last,
		&event,urb,timeout_ms);
	bool seen=XHCI_TRB_GET_TYPE(event.control)==XHCI_TRB_TRANSFER_EVENT;
	if(completed)*completed=false;
	if(!seen){
		if(actual)*actual=0;
		if (r)
			xhci_trace_transfer_failure(xhci, xdev, ring, dci, first, last,
						    expected, NULL, requested, 0, urb,
						    "wait", r, 0, false);
		return r;
	}
	validation=td_event_actual(ring,first,last,&event,requested,&transferred);
	if(validation!=0){
		xhci->running=false;
		if(actual)*actual=0;
		xhci_trace_transfer_failure(xhci, xdev, ring, dci, first, last,
					    expected, &event, requested, 0, urb,
					    "td-validation", r, validation, false);
		return validation;
	}
	if(completed)*completed=true;
	if(actual)*actual=transferred;
	if (r)
		xhci_trace_transfer_failure(xhci, xdev, ring, dci, first, last,
					    expected, &event, requested, transferred, urb,
					    "completion", r, 0, true);
	return r;
}

bool xhci_recover_transfer(xhci_controller*xhci,xhci_device*xdev,uint8_t dci,unsigned stream_id,bool completed){
	if(completed)return true;
	if(xhci_abort_endpoint(xhci,xdev,dci,stream_id)==0)return true;
	/* Keep the DMA buffer allocated if the endpoint could not be stopped. */
	xhci->running=false;
	return false;
}
