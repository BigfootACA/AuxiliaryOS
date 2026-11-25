/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Allwinner MUSB device controller and gadget endpoint support. */

#define TAG "sunxi-musb-gadget"
#include"gadget-controller.h"

sunxi_musb_request*sunxi_musb_first_request(sunxi_musb_ep*ep){
	list*node=ep&&ep->requests.head?ep->requests.head:NULL;
	if(node)return container_of(node,sunxi_musb_request,request.queue);
	return NULL;
}

void sunxi_musb_done_append(sunxi_musb_request**head,sunxi_musb_request**tail,sunxi_musb_request*request,int status,size_t actual){
	request->done_next=NULL;
	request->done_status=status;
	request->done_actual=MIN(actual,request->request.length);
	if(*tail)(*tail)->done_next=request;else *head=request;
	*tail=request;
}

void sunxi_musb_finish_requests(sunxi_musb_request*head){
	while(head){
		sunxi_musb_request*next=head->done_next;
		usb_ep*ep=head->request.ep;
		head->done_next=NULL;
		head->zero_sent=false;
		usb_gadget_giveback_request(ep,&head->request,head->done_status,head->done_actual);
		head=next;
	}
}

void sunxi_musb_detach_request_locked(
	sunxi_musb_ep*ep,sunxi_musb_request*request,int status,
	sunxi_musb_request**head,sunxi_musb_request**tail
){
	list_queue_remove(&ep->requests,&request->request.queue);
	sunxi_musb_done_append(head,tail,request,status,request->request.actual);
}

void sunxi_musb_detach_endpoint_locked(sunxi_musb_ep*ep,int status,sunxi_musb_request**head,sunxi_musb_request**tail){
	sunxi_musb_request*request;
	while((request=sunxi_musb_first_request(ep))!=NULL)
		sunxi_musb_detach_request_locked(ep,request,status,head,tail);
	ep->packet_pending=0;
	ep->tx_pending=false;
}

void sunxi_musb_detach_all_locked(sunxi_musb*musb,int status,sunxi_musb_request**head,sunxi_musb_request**tail){
	sunxi_musb_detach_endpoint_locked(&musb->ep0,status,head,tail);
	for(unsigned i=0;i<musb->gadget_ep_count;i++)
		sunxi_musb_detach_endpoint_locked(&musb->gadget_eps[i],status,head,tail);
}

void sunxi_musb_ep0_abort_locked(sunxi_musb*musb,sunxi_musb_ep0_state state){
	musb->ep0_state=state;
	musb->ep0_generation++;
	musb->ep0_host_length=0;
	musb->ep0_transferred=0;
	musb->ep0_internal_length=0;
	musb->ep0.packet_pending=0;
	musb->ep0.tx_pending=false;
	musb->ep0_internal=false;
	musb->pending_address_valid=false;
	musb->ep0_delayed_status=false;
	musb->ep0_setup_pending=false;
	musb->ep0_status_waiting=false;
	musb->ep0_dataend_pending=false;
}

uint16_t sunxi_musb_tx_preserve(uint16_t csr){
	return csr|MUSB_TXCSR_P_INCOMPTX|MUSB_TXCSR_P_SENTSTALL|
		MUSB_TXCSR_P_UNDERRUN|MUSB_TXCSR_FIFONOTEMPTY;
}

uint16_t sunxi_musb_rx_preserve(uint16_t csr){
	return csr|MUSB_RXCSR_P_SENTSTALL|MUSB_RXCSR_P_OVERRUN|
		MUSB_RXCSR_RXPKTRDY;
}

int sunxi_musb_configure_endpoint_locked(sunxi_musb_ep*ep){
	sunxi_musb*musb=ep->controller;
	uint16_t csr;
	if(!ep->configured||!musb->gadget_active)return 0;
	sunxi_musb_select(musb,ep->number);
	if(ep->direction_in){
		sunxi_musb_ep_writew(musb,MUSB_EP_TXMAXP,ep->hw_maxpacket);
		csr=MUSB_TXCSR_MODE|MUSB_TXCSR_CLRDATATOG|
			MUSB_TXCSR_FLUSHFIFO;
		if(ep->type==USB_ENDPOINT_XFER_ISOC)csr|=MUSB_TXCSR_P_ISO;
		if(ep->ep.halted)csr|=MUSB_TXCSR_P_SENDSTALL;
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
		sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,sunxi_musb_readw(musb,SUNXI_MUSB_INTRTXE)|BIT(ep->number));
	}else{
		sunxi_musb_ep_writew(musb,MUSB_EP_RXMAXP,ep->hw_maxpacket);
		csr=MUSB_RXCSR_CLRDATATOG|MUSB_RXCSR_FLUSHFIFO;
		if(ep->type==USB_ENDPOINT_XFER_ISOC)csr|=MUSB_RXCSR_P_ISO;
		else if(ep->type==USB_ENDPOINT_XFER_INT)csr|=MUSB_RXCSR_DISNYET;
		if(ep->ep.halted)csr|=MUSB_RXCSR_P_SENDSTALL;
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,csr);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,csr);
		sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,sunxi_musb_readw(musb,SUNXI_MUSB_INTRRXE)|BIT(ep->number));
	}
	return 0;
}

int sunxi_musb_ep_enable_op(usb_ep*usb_ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb*musb=ep?ep->controller:NULL;
	uint16_t raw,packet;
	unsigned mult;
	uint8_t address,type,configdata;
	uintn_t flags;
	int r=0;
	if(unlikely(!musb||!desc||ep->number==0U||comp_desc))RET(EINVAL);
	address=desc->bEndpointAddress;
	type=desc->bmAttributes&USB_ENDPOINT_XFERTYPE_MASK;
	raw=usb_get_le16(&desc->wMaxPacketSize);
	packet=raw&0x7ffU;
	mult=((raw>>11)&3U)+1U;
	if(
		address!=ep->ep.address||!packet||packet>SUNXI_MUSB_FIFO_BYTES||
		type==USB_ENDPOINT_XFER_CONTROL||(raw&0xe000U)||mult>3U||packet>SUNXI_MUSB_FIFO_BYTES/mult||
		(mult>1U&&type!=USB_ENDPOINT_XFER_ISOC&&type!=USB_ENDPOINT_XFER_INT)
	)RET(EINVAL);
	if(mult>1U){
		if(musb->cfg->no_configdata)configdata=SUNXI_MUSB_CONFIGDATA_FALLBACK;
		else configdata=sunxi_musb_readb(musb,SUNXI_MUSB_CONFIGDATA);
		if(!(configdata&(ep->direction_in?SUNXI_MUSB_CONFIGDATA_HBTXE:SUNXI_MUSB_CONFIGDATA_HBRXE)))RET(ENOTSUP);
	}
	flags=spinlock_lock_irqsave(&musb->lock);
	if(ep->configured)r=EALREADY;
	else if(musb->removing)r=ENODEV;
	else{
		ep->type=type;
		ep->configured=true;
		ep->ep.maxpacket=packet;
		ep->hw_maxpacket=raw;
		ep->transfer_limit=(size_t)packet*mult;
		r=sunxi_musb_configure_endpoint_locked(ep);
		if(r){
			ep->configured=false;
			ep->hw_maxpacket=0;
			ep->transfer_limit=0;
		}
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return r;
}

int sunxi_musb_ep_disable_op(usb_ep*usb_ep){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb*musb=ep?ep->controller:NULL;
	sunxi_musb_request*done=NULL,*tail=NULL;
	uintn_t flags;
	if(unlikely(!musb||!ep->number))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(ep->configured&&musb->gadget_active){
		sunxi_musb_select(musb,ep->number);
		if(ep->direction_in){
			uint16_t mask=sunxi_musb_readw(musb,SUNXI_MUSB_INTRTXE);
			sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,mask&~BIT(ep->number));
			sunxi_musb_ep_writew(musb,MUSB_EP_TXMAXP,0);
		}else{
			uint16_t mask=sunxi_musb_readw(musb,SUNXI_MUSB_INTRRXE);
			sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,mask&~BIT(ep->number));
			sunxi_musb_ep_writew(musb,MUSB_EP_RXMAXP,0);
		}
		sunxi_musb_flush_endpoint(musb,ep->number,ep->direction_in);
	}
	sunxi_musb_detach_endpoint_locked(ep,ESHUTDOWN,&done,&tail);
	ep->configured=false;
	ep->type=0;
	ep->hw_maxpacket=0;
	ep->transfer_limit=0;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	return 0;
}

usb_request*sunxi_musb_ep_alloc_request_op(usb_ep*usb_ep){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb_request*request;
	if(unlikely(!ep||!ep->controller))return PSETERR(EINVAL);
	if(unlikely(!(request=zalloc(sizeof(*request)))))return PSETERR(ENOMEM);
	request->endpoint=ep;
	request->request.dma=UINT64_MAX;
	return &request->request;
}

void sunxi_musb_ep_free_request_op(usb_ep*usb_ep,usb_request*usb_request){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb_request*request=sunxi_musb_request_from_usb(usb_request);
	if(!ep||!request||request->endpoint!=ep||usb_request->queued)return;
	free(request);
}

void sunxi_musb_kick_in_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail){
	sunxi_musb*musb=ep->controller;
	sunxi_musb_request*request;
	size_t remaining,packet;
	uint16_t csr;
	if(ep->tx_pending||ep->ep.halted||!ep->configured||!musb->gadget_active)return;
	request=sunxi_musb_first_request(ep);
	if(!request)return;
	remaining=request->request.length-request->request.actual;
	if(!remaining){
		if(
			!request->request.length||
			(request->request.zero&&!request->zero_sent&&!(request->request.length%ep->ep.maxpacket))
		){
			packet=0;
			request->zero_sent=true;
		}else{
			sunxi_musb_detach_request_locked(ep,request,0,done,tail);
			sunxi_musb_kick_in_locked(ep,done,tail);
			return;
		}
	}else packet=MIN(remaining,ep->transfer_limit);
	sunxi_musb_select(musb,ep->number);
	if(packet)sunxi_musb_fifo_write(musb,ep->number,(uint8_t*)request->request.buf+request->request.actual,packet);
	csr=sunxi_musb_tx_preserve(sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR));
	csr&=~(MUSB_TXCSR_P_SENTSTALL|MUSB_TXCSR_P_UNDERRUN);
	csr|=MUSB_TXCSR_TXPKTRDY;
	if(ep->type==USB_ENDPOINT_XFER_ISOC)csr|=MUSB_TXCSR_P_ISO;
	sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
	ep->packet_pending=packet;
	ep->tx_pending=true;
}

void sunxi_musb_kick_out_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail){
	sunxi_musb*musb=ep->controller;
	while(ep->configured&&!ep->ep.halted&&musb->gadget_active){
		sunxi_musb_request*request=sunxi_musb_first_request(ep);
		uint16_t csr,count;
		size_t remaining,copy;
		int status=0;
		bool complete;
		if(!request)return;
		sunxi_musb_select(musb,ep->number);
		csr=sunxi_musb_ep_readw(musb,MUSB_EP_RXCSR);
		if(!(csr&MUSB_RXCSR_RXPKTRDY))return;
		count=sunxi_musb_ep_readw(musb,MUSB_EP_RXCOUNT);
		remaining=request->request.length-request->request.actual;
		copy=MIN((size_t)count,remaining);
		if(copy)sunxi_musb_fifo_read(musb,ep->number,(uint8_t*)request->request.buf+request->request.actual,copy);
		if(count>copy)sunxi_musb_fifo_read(musb,ep->number,NULL,count-copy);
		request->request.actual+=copy;
		if(csr&MUSB_RXCSR_P_OVERRUN)status=EOVERFLOW;
		if(count>remaining)status=EOVERFLOW;
		complete=status||count<ep->ep.maxpacket||
			request->request.actual==request->request.length;
		csr=sunxi_musb_rx_preserve(csr)&~(MUSB_RXCSR_RXPKTRDY|
			MUSB_RXCSR_P_OVERRUN|MUSB_RXCSR_P_SENTSTALL);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,csr);
		if(!complete)continue;
		if(!status&&count<ep->ep.maxpacket&&request->request.short_not_ok)
			status=EREMOTEIO;
		sunxi_musb_detach_request_locked(ep,request,status,done,tail);
	}
}

static bool sunxi_musb_ep0_can_queue_locked(sunxi_musb*musb,usb_request*request){
	if(!musb->gadget_active||!musb->gadget_started||musb->gadget_event_blocked||musb->removing)return false;
	if(musb->ep0_state==SUNXI_MUSB_EP0_DATA_IN||musb->ep0_state==SUNXI_MUSB_EP0_DATA_OUT)return true;
	return musb->ep0_state==SUNXI_MUSB_EP0_STATUS_IN&&
		!request->length&&(musb->ep0_delayed_status||(!musb->ep0_host_length&&musb->ep0_setup_pending));
}

static dma_direction sunxi_musb_request_dma_direction(const sunxi_musb_ep*ep){
	bool direction_in=ep->number?ep->direction_in:(ep->controller->ep0_setup.bRequestType&USB_DIR_IN)!=0;
	if(direction_in)return DMA_TO_DEVICE;
	return DMA_FROM_DEVICE;
}

int sunxi_musb_ep0_load_in_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail){
	sunxi_musb_ep*ep=&musb->ep0;
	sunxi_musb_request*request=sunxi_musb_first_request(ep);
	const uint8_t*buffer;
	size_t available,host_remaining,packet;
	bool need_zero=false,terminal;
	uint16_t csr;
	if(ep->tx_pending||musb->ep0_state!=SUNXI_MUSB_EP0_DATA_IN)return 0;
	if(musb->ep0_internal){
		available=musb->ep0_internal_length-musb->ep0_transferred;
		buffer=musb->ep0_response+musb->ep0_transferred;
		need_zero=!available&&musb->ep0_internal_length<musb->ep0_host_length&&
			!(musb->ep0_internal_length%SUNXI_MUSB_EP0_FIFO_BYTES);
	}else{
		if(!request)return EAGAIN;
		available=request->request.length-request->request.actual;
		buffer=(const uint8_t*)request->request.buf+request->request.actual;
		need_zero=!available&&!request->zero_sent&&
			request->request.length<musb->ep0_host_length&&
			!(request->request.length%SUNXI_MUSB_EP0_FIFO_BYTES);
		if(need_zero)request->zero_sent=true;
	}
	host_remaining=musb->ep0_host_length-musb->ep0_transferred;
	if(!host_remaining){
		if(request)sunxi_musb_detach_request_locked(ep,request,0,done,tail);
		return 0;
	}
	if(!available&&!need_zero){
		if(request)sunxi_musb_detach_request_locked(ep,request,EPROTO,done,tail);
		return EPROTO;
	}
	packet=MIN(MIN(available,host_remaining),(size_t)SUNXI_MUSB_EP0_FIFO_BYTES);
	terminal=packet<SUNXI_MUSB_EP0_FIFO_BYTES||packet==host_remaining;
	sunxi_musb_select(musb,0);
	if(packet)sunxi_musb_fifo_write(musb,0,buffer,packet);
	csr=MUSB_CSR0_TXPKTRDY;
	if(musb->ep0_setup_pending)csr|=MUSB_CSR0_P_SVDRXPKTRDY;
	if(terminal)csr|=MUSB_CSR0_P_DATAEND;
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,csr);
	musb->ep0_setup_pending=false;
	musb->ep0_dataend_pending=terminal;
	ep->packet_pending=packet;
	ep->tx_pending=true;
	if(terminal)musb->ep0_state=SUNXI_MUSB_EP0_STATUS_OUT;
	return 0;
}

void sunxi_musb_ep0_finish_status_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail,bool*delayed_complete){
	sunxi_musb_request*request=sunxi_musb_first_request(&musb->ep0);
	if(request)sunxi_musb_detach_request_locked(&musb->ep0,request,0,done,tail);
	if(musb->pending_address_valid){
		sunxi_musb_select(musb,0);
		sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,musb->pending_address);
		usb_gadget_set_state(&musb->gadget,musb->pending_address?USB_STATE_ADDRESS:USB_STATE_DEFAULT);
		musb->pending_address_valid=false;
	}
	spinlock_lock(&musb->gadget.state_lock);
	*delayed_complete=musb->gadget.delayed_status_pending;
	spinlock_unlock(&musb->gadget.state_lock);
	musb->ep0_state=SUNXI_MUSB_EP0_SETUP;
	musb->ep0_internal=false;
	musb->ep0_delayed_status=false;
	musb->ep0_setup_pending=false;
	musb->ep0_status_waiting=false;
	musb->ep0_dataend_pending=false;
	musb->ep0_transferred=0;
	musb->ep0_internal_length=0;
}

void sunxi_musb_ep0_kick_out_locked(sunxi_musb*musb,sunxi_musb_request**done,sunxi_musb_request**tail){
	sunxi_musb_ep*ep=&musb->ep0;
	sunxi_musb_request*request=sunxi_musb_first_request(ep);
	uint16_t csr,count;
	size_t request_remaining,host_remaining,copy;
	int status=0;
	bool terminal;
	if(!request||musb->ep0_state!=SUNXI_MUSB_EP0_DATA_OUT)return;
	sunxi_musb_select(musb,0);
	csr=sunxi_musb_ep_readw(musb,MUSB_EP_CSR0);
	if(!(csr&MUSB_CSR0_RXPKTRDY))return;
	count=sunxi_musb_ep_readw(musb,MUSB_EP_COUNT0);
	request_remaining=request->request.length-request->request.actual;
	host_remaining=musb->ep0_host_length-musb->ep0_transferred;
	copy=MIN(MIN((size_t)count,request_remaining),host_remaining);
	if(copy)sunxi_musb_fifo_read(musb,0,(uint8_t*)request->request.buf+request->request.actual,copy);
	if(count>copy)sunxi_musb_fifo_read(musb,0,NULL,count-copy);
	request->request.actual+=copy;
	musb->ep0_transferred+=count;
	if(count>request_remaining||count>host_remaining)status=EOVERFLOW;
	terminal=status||count<SUNXI_MUSB_EP0_FIFO_BYTES||
		musb->ep0_transferred>=musb->ep0_host_length||
		request->request.actual>=request->request.length;
	musb->ep0_setup_pending=false;
	if(!terminal){
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY);
		return;
	}
	if(!status&&count<SUNXI_MUSB_EP0_FIFO_BYTES&&request->request.short_not_ok)status=EREMOTEIO;
	sunxi_musb_detach_request_locked(ep,request,status,done,tail);
	musb->ep0_state=SUNXI_MUSB_EP0_STATUS_IN;
	musb->ep0_status_waiting=true;
	musb->ep0_dataend_pending=false;
}

void sunxi_musb_ep0_start_status(sunxi_musb*musb){
	uintn_t flags;
	if(unlikely(!musb))return;
	flags=spinlock_lock_irqsave(&musb->lock);
	if(
		musb->ep0_status_waiting&&musb->gadget_active&&musb->gadget_started&&
		!musb->gadget_event_blocked&&!musb->removing&&musb->ep0_state==SUNXI_MUSB_EP0_STATUS_IN
	){
		sunxi_musb_select(musb,0);
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY|MUSB_CSR0_P_DATAEND);
		musb->ep0_status_waiting=false;
		musb->ep0_dataend_pending=true;
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
}

int sunxi_musb_ep_queue_op(usb_ep*usb_ep,usb_request*usb_request){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb_request*request=sunxi_musb_request_from_usb(usb_request);
	sunxi_musb*musb=ep?ep->controller:NULL;
	sunxi_musb_request*done=NULL,*tail=NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!musb||!request||request->endpoint!=ep))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(!ep->number){
		if(sunxi_musb_first_request(ep))r=EBUSY;
		else if(!sunxi_musb_ep0_can_queue_locked(musb,usb_request))r=ESHUTDOWN;
	}else if(
		!ep->configured||!musb->gadget_active||!musb->gadget_started||musb->gadget_event_blocked||
		musb->gadget.speed==USB_SPEED_UNKNOWN||musb->removing
	)r=ESHUTDOWN;
	if(r)goto out;
	if(usb_request->dma_mapped&&usb_request->length){
		if(usb_request->dma==UINT64_MAX){
			r=EINVAL;
			goto out;
		}
		dma_sync_single_for_cpu(musb->dev,usb_request->dma,usb_request->length,sunxi_musb_request_dma_direction(ep));
	}
	request->zero_sent=false;
	list_queue_push(&ep->requests,&usb_request->queue);
	if(!ep->number){
		if(musb->ep0_setup_pending)goto out;
		if(musb->ep0_state==SUNXI_MUSB_EP0_DATA_IN)
			r=sunxi_musb_ep0_load_in_locked(musb,&done,&tail);
		else if(musb->ep0_state==SUNXI_MUSB_EP0_DATA_OUT)
			sunxi_musb_ep0_kick_out_locked(musb,&done,&tail);
		else if(musb->ep0_state==SUNXI_MUSB_EP0_STATUS_IN&&musb->ep0_delayed_status){
			sunxi_musb_select(musb,0);
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_DATAEND);
			musb->ep0_delayed_status=false;
			musb->ep0_dataend_pending=true;
		}
	}else if(ep->direction_in)sunxi_musb_kick_in_locked(ep,&done,&tail);
	else sunxi_musb_kick_out_locked(ep,&done,&tail);
	if(r&&usb_request->queue.prev==NULL&&usb_request->queue.next==NULL&&ep->requests.head!=&usb_request->queue)r=0;
out:
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	sunxi_musb_ep0_start_status(musb);
	return r;
}

int sunxi_musb_ep_dequeue_op(usb_ep*usb_ep,usb_request*usb_request){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb_request*request=sunxi_musb_request_from_usb(usb_request);
	sunxi_musb*musb=ep?ep->controller:NULL;
	sunxi_musb_request*done=NULL,*tail=NULL,*at;
	uintn_t flags;
	bool ep0_cancelled=false;
	int r=0;
	if(unlikely(!musb||!request||request->endpoint!=ep))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	for(at=sunxi_musb_first_request(ep);at&&at!=request;){
		list*next=at->request.queue.next;
		at=next?container_of(next,sunxi_musb_request,request.queue):NULL;
	}
	if(!at)r=ENOENT;
	else{
		if(at==sunxi_musb_first_request(ep)){
			if(ep->tx_pending){
				sunxi_musb_flush_endpoint(musb,ep->number,true);
				ep->tx_pending=false;
				ep->packet_pending=0;
			}else if(ep->number&&!ep->direction_in)
				sunxi_musb_flush_endpoint(musb,ep->number,false);
		}
		sunxi_musb_detach_request_locked(ep,request,ECONNRESET,&done,&tail);
		if(!ep->number){
			ep0_cancelled=true;
			/* Abort the control transaction in hardware as well as software. */
			sunxi_musb_flush_endpoint(musb,0,false);
			sunxi_musb_ep0_stall_locked(musb);
		}else if(ep->direction_in)sunxi_musb_kick_in_locked(ep,&done,&tail);
		else sunxi_musb_kick_out_locked(ep,&done,&tail);
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	if(ep0_cancelled)(void)usb_gadget_complete_delayed_status(&musb->gadget,ECONNRESET);
	return r;
}
