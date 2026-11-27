#include "xhci-transfer.h"

int xhci_build_control_td(xhci_controller *xhci, xhci_device *xdev,
			  const usb_ctrlrequest *request, dma_addr_t dma,
			  size_t length, struct xhci_control_td *td)
{
	xhci_endpoint *ep;
	dma_addr_t queued;
	uint64_t setup = 0;
	uint32_t trt = 0;
	size_t remaining = length, offset = 0;
	unsigned int data_trbs;
	bool in;

	if (!td)
		return EINVAL;
	memzero(td, sizeof(*td));
	if (!xhci || !xdev || !request)
		return EINVAL;
	ep = &xdev->endpoints[1];
	if (length && !ep->max_packet)
		return EINVAL;
	data_trbs = xhci_trb_count(dma, length);
	if (data_trbs + 2U >= ep->ring.count)
		return EMSGSIZE;
	in = !!(request->bRequestType & USB_DIR_IN);
	if (length && xhci->version >= 0x100)
		trt = in ? 3U : 2U;
	memcpy(&setup, request, sizeof(*request));
	if (!xhci_ring_enqueue_staged(xhci, &ep->ring, setup, 8,
				      XHCI_TRB_TYPE(XHCI_TRB_SETUP) | XHCI_TRB_IDT |
				      (trt << 16), &td->setup))
		return ENOSPC;
	for (unsigned int i = 0; i < data_trbs; i++) {
		size_t chunk = xhci_trb_chunk(dma + offset, remaining);
		size_t td_size = 0;
		bool more = i + 1U < data_trbs;
		uint32_t control = XHCI_TRB_TYPE(i ? XHCI_TRB_NORMAL : XHCI_TRB_DATA);

		if (more)
			control |= XHCI_TRB_CHAIN;
		if (xhci->version < 0x100)
			td_size = remaining >> 10;
		else if (more)
			td_size = length / ep->max_packet + !!(length % ep->max_packet) -
				  (offset + chunk) / ep->max_packet;
		if (in) {
			control |= XHCI_TRB_ISP;
			if (!i)
				control |= XHCI_TRB_DIR_IN;
		}
		if (!xhci_ring_enqueue(xhci, &ep->ring, dma + offset,
				       (uint32_t)chunk | ((uint32_t)MIN(td_size, 31U) << 17),
				       control, &queued))
			return ENOSPC;
		if (!i)
			td->first_data = queued;
		offset += chunk;
		remaining -= chunk;
	}
	if (!xhci_ring_enqueue(xhci, &ep->ring, 0, 0,
			       XHCI_TRB_TYPE(XHCI_TRB_STATUS) | XHCI_TRB_IOC |
				(!length || !in ? XHCI_TRB_DIR_IN : 0), &td->status))
		return ENOSPC;
	return 0;
}

static int submit_control(xhci_controller*xhci,xhci_device*xdev,usb_urb*urb){
	xhci_endpoint*ep=&xdev->endpoints[1];
	xhci_bounce bounce;
	struct xhci_control_td td;
	bool in=!!(urb->setup_packet.bRequestType&USB_DIR_IN);
	bool dma_safe=true;
	bool completed=false;
	bool submission_locked=false;
	size_t actual=0;
	int r;
	if(
		(urb->setup_packet.bRequestType&(USB_TYPE_MASK|USB_RECIP_MASK|USB_DIR_IN))==(USB_TYPE_STANDARD|USB_RECIP_DEVICE)&&
		urb->setup_packet.bRequest==USB_REQ_SET_ADDRESS
	){
		return xhci_address_device(xhci,xdev,false);
	}
	CHKRET(xhci_update_ep0(xhci,xdev));
	if((r=xhci_bounce_map(xhci,urb,in,&bounce))!=0)return r;
	if((r=xhci_submission_begin(xhci))!=0)goto done;
	submission_locked=true;
	r = xhci_build_control_td(xhci, xdev, &urb->setup_packet, bounce.dma,
				  bounce.length, &td);
	if(!r)r=xhci_ring_publish(xhci,&ep->ring,td.setup);
	if(!r){
		mem_barrier();
		mmio_write32(xhci->doorbells+xdev->slot_id*4U,1);
	}
	xhci_submission_end(xhci);
	submission_locked=false;
	if(r)goto done;
	if(bounce.length){
		r = xhci_wait_td(xhci, xdev, &ep->ring, 1, td.first_data, td.status,
				 td.status, bounce.length, &actual, &completed, urb,
				 urb->timeout_ms);
		urb->actual_length=actual;
		if(r){
			dma_safe=xhci_recover_transfer(xhci,xdev,1,0,completed);
			goto done;
		}
		if(actual<bounce.length){
			xhci_trb status_event={0};
			r=xhci_wait_transfer(xhci,xdev->slot_id,1,td.status,
				&ep->ring,td.status,td.status,&status_event,urb,
				urb->timeout_ms);
			completed=XHCI_TRB_GET_TYPE(status_event.control)==
				XHCI_TRB_TRANSFER_EVENT;
			if(r){
				dma_safe=xhci_recover_transfer(xhci,xdev,1,0,completed);
				goto done;
			}
		}
	} else {
		r = xhci_wait_td(xhci, xdev, &ep->ring, 1, td.status, td.status,
				 td.status, 0, NULL, &completed, urb, urb->timeout_ms);
	}
	if(r)dma_safe=xhci_recover_transfer(xhci,xdev,1,0,completed);
	if(!r&&!bounce.length)urb->actual_length=0;
	if(
		!r&&(urb->setup_packet.bRequestType&USB_TYPE_MASK)==USB_TYPE_STANDARD&&
		urb->setup_packet.bRequest==USB_REQ_CLEAR_FEATURE&&
		(urb->setup_packet.bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&
		usb_get_le16(&urb->setup_packet.wValue)==USB_ENDPOINT_HALT
	)r=xhci_reset_endpoint(xhci,xdev,(uint8_t)usb_get_le16(&urb->setup_packet.wIndex));
	if(
		!r&&(urb->setup_packet.bRequestType&USB_TYPE_MASK)==USB_TYPE_STANDARD&&
		(urb->setup_packet.bRequest==USB_REQ_SET_CONFIGURATION||urb->setup_packet.bRequest==USB_REQ_SET_INTERFACE)
	)r=xhci_drop_endpoints(xhci,xdev);
done:
	if(submission_locked)xhci_submission_end(xhci);
	if(dma_safe)xhci_bounce_unmap(xhci,urb,&bounce,r==0);
	/* Endpoint-owned pages remain pinned with the quarantined device. */
	else if(bounce.cpu&&!bounce.endpoint_owned){
		WARN_ON(xdev->quarantine_cpu!=NULL);
		xdev->quarantine_cpu=bounce.cpu;
		xdev->quarantine_dma=bounce.dma;
		xdev->quarantine_length=bounce.length;
		memzero(&bounce,sizeof(bounce));
	}
	return r;
}

static int submit_normal(xhci_controller*xhci,xhci_device*xdev,usb_urb*urb){
	xhci_endpoint*ep;
	xhci_ring*ring;
	xhci_bounce bounce;
	dma_addr_t first=0;
	dma_addr_t last=0;
	bool in=!!(urb->endpoint_address&USB_DIR_IN);
	bool dma_safe=true;
	bool completed=false;
	bool submission_locked=false;
	bool zero_packet;
	unsigned count;
	unsigned ring_enqueue;
	uint8_t ring_cycle,first_cycle=0;
	size_t remaining;
	size_t offset=0;
	size_t actual=0;
	int r;
	CHKRET(xhci_configure_endpoint(xhci,xdev,urb->endpoint));
	ep=&xdev->endpoints[(urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK)*2U+in];
	if(ep->stream_info){
		if(!urb->stream_id||urb->stream_id>=ep->stream_info->stream_count)RET(EINVAL);
		ring=&ep->stream_info->rings[urb->stream_id];
	}else{
		if(urb->stream_id)RET(EINVAL);
		ring=&ep->ring;
	}
	ring_enqueue=ring->enqueue;
	ring_cycle=ring->cycle;
	if((r=xhci_bounce_map(xhci,urb,in,&bounce))!=0)return r;
	count=xhci_trb_count(bounce.dma,bounce.length);
	zero_packet=urb->type==USB_TRANSFER_BULK&&!in&&bounce.length&&
		(urb->transfer_flags&USB_ZERO_PACKET)&&
		bounce.length%urb->endpoint->max_packet_size==0;
	if(zero_packet)count++;
	if(!count)count=1;
	if(count>=ring->count){
		r=EMSGSIZE;
		goto done;
	}
	if((r=xhci_submission_begin(xhci))!=0)goto done;
	submission_locked=true;
	remaining=bounce.length;
	for(unsigned i=0;i<count;i++){
		xhci_trb*queued;
		size_t chunk=remaining?xhci_trb_chunk(bounce.dma+offset,remaining):0;
		unsigned left=count-i-1U;
		uint32_t control=XHCI_TRB_TYPE(XHCI_TRB_NORMAL);
		if(left)control|=XHCI_TRB_CHAIN;
		else control|=XHCI_TRB_IOC;
		if(in)control|=XHCI_TRB_ISP;
		if(i)queued=xhci_ring_enqueue(xhci,ring,chunk?bounce.dma+offset:0,(uint32_t)chunk|(MIN(left,31U)<<17),control,&last);
		else queued=xhci_ring_enqueue_staged(
			xhci,ring,chunk?bounce.dma+offset:0,(uint32_t)chunk|(MIN(left,31U)<<17),control,&last
		);
		if(!queued){
			r=ENOSPC;
			goto done;
		}
			if(!i)first=last,first_cycle=ring->cycle;
		offset+=chunk;
		remaining-=chunk;
	}
#ifdef CONFIG_FULL_SELFTEST
	/* The first TRB is still software-owned, so the device cannot execute it. */
	if((r=usb_test_gate_enter(urb,xhci_ring_trb_is_staged(ring,first,first_cycle)))!=0){
		xhci_ring_rollback(xhci,ring,ring_enqueue,ring_cycle,first,count);
		goto done;
	}
#endif
	if((r=xhci_ring_publish(xhci,ring,first))!=0){
		xhci_ring_rollback(xhci,ring,ring_enqueue,ring_cycle,first,count);
		goto done;
	}
	mem_barrier();
	mmio_write32(xhci->doorbells+xdev->slot_id*4U,ep->dci|(urb->stream_id<<16));
	xhci_submission_end(xhci);
	submission_locked=false;
	r=xhci_wait_td(xhci,xdev,ring,ep->dci,first,last,in?0:last,bounce.length,&actual,&completed,urb,urb->timeout_ms);
	urb->actual_length=actual;
	if(r)dma_safe=xhci_recover_transfer(xhci,xdev,ep->dci,urb->stream_id,completed);
done:
	if(submission_locked)xhci_submission_end(xhci);
#ifndef CONFIG_FULL_SELFTEST
	(void)ring_enqueue;
	(void)ring_cycle;
	(void)first_cycle;
#endif
	if(dma_safe)xhci_bounce_unmap(xhci,urb,&bounce,r==0);
	else if(bounce.cpu&&!bounce.endpoint_owned){
		WARN_ON(xdev->quarantine_cpu!=NULL);
		xdev->quarantine_cpu=bounce.cpu;
		xdev->quarantine_dma=bounce.dma;
		xdev->quarantine_length=bounce.length;
		memzero(&bounce,sizeof(bounce));
	}
	return r;
}

static bool control_reconfigures_endpoints(const usb_urb*urb){
	if(urb->type!=USB_TRANSFER_CONTROL)return false;
	if((urb->setup_packet.bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD)return false;
	return urb->setup_packet.bRequest==USB_REQ_SET_CONFIGURATION||urb->setup_packet.bRequest==USB_REQ_SET_INTERFACE;
}

static uint8_t control_halt_endpoint(const usb_urb*urb){
	uint16_t index;
	uint8_t address,number;
	if(
		urb->type!=USB_TRANSFER_CONTROL||(urb->setup_packet.bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD||
		urb->setup_packet.bRequest!=USB_REQ_CLEAR_FEATURE||
		(urb->setup_packet.bRequestType&USB_RECIP_MASK)!=USB_RECIP_ENDPOINT||
		usb_get_le16(&urb->setup_packet.wValue)!=USB_ENDPOINT_HALT
	)return 0;
	index=usb_get_le16(&urb->setup_packet.wIndex);
	address=(uint8_t)index;
	number=address&USB_ENDPOINT_NUMBER_MASK;
	return number?(uint8_t)(number*2U+!!(address&USB_DIR_IN)):0;
}

int xhci_submit_urb(usb_hcd*hcd,usb_urb*urb){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev=urb&&urb->dev?urb->dev->hcd_data:NULL;
	xhci_endpoint*ep;
	uint8_t dci,extra;
	unsigned locked=0;
	bool reconfigure=false;
	int r;
	if(unlikely(!xhci||!xdev))RET(ENODEV);
	if(unlikely(!__atomic_load_n(&xhci->running,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->submissions_blocked,__ATOMIC_ACQUIRE))){
		return ENODEV;
	}
	dci=urb->type==USB_TRANSFER_CONTROL?1:
		(uint8_t)((urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK)*2U+!!(urb->endpoint_address&USB_DIR_IN));
	if(dci>=XHCI_MAX_ENDPOINT_CONTEXTS){
		r=EINVAL;
		goto unlock;
	}
	ep=&xdev->endpoints[dci];
	reconfigure=control_reconfigures_endpoints(urb);
	extra=control_halt_endpoint(urb);
	if(reconfigure){
		for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
			if((r=mutex_lock_uninterruptible(&xdev->endpoints[i].transfer_lock))!=0)goto unlock;
			locked++;
		}
	}else{
		if((r=mutex_lock_uninterruptible(&ep->transfer_lock))!=0)goto unlock;
		locked=1;
		if(extra&&extra!=dci&&(r=mutex_lock_uninterruptible(&xdev->endpoints[extra].transfer_lock))!=0)goto unlock;
		if(extra&&extra!=dci)locked=2;
	}
	/* A preceding request may have quarantined this endpoint while we waited. */
	if(!__atomic_load_n(&xhci->running,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->submissions_blocked, __ATOMIC_ACQUIRE))r=ENODEV;
	else if(urb->type==USB_TRANSFER_CONTROL)r=submit_control(xhci,xdev,urb);
	else if(urb->type==USB_TRANSFER_ISOCHRONOUS)r=xhci_submit_isochronous(xhci,xdev,urb);
	else if(urb->type==USB_TRANSFER_BULK||urb->type==USB_TRANSFER_INTERRUPT)r=submit_normal(xhci,xdev,urb);
	else r=ENOTSUP;
	unlock:
	if(reconfigure)while(locked)mutex_unlock(&xdev->endpoints[locked--].transfer_lock);
	else{
		if(locked==2)mutex_unlock(&xdev->endpoints[extra].transfer_lock);
		if(locked)mutex_unlock(&ep->transfer_lock);
	}
	return r;
}
