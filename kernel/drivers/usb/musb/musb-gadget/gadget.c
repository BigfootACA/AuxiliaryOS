#define TAG "sunxi-musb-gadget"
#include"gadget-controller.h"

static int sunxi_musb_ep_set_halt_op(usb_ep*usb_ep,bool value){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb*musb=ep?ep->controller:NULL;
	sunxi_musb_request*done=NULL,*tail=NULL;
	uint16_t csr;
	uintn_t flags;
	bool ep0_aborted=false;
	int r=0;
	if(unlikely(!musb))RET(EINVAL);
	if(ep->number&&(!ep->configured||ep->type==USB_ENDPOINT_XFER_ISOC))
		RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(value&&sunxi_musb_first_request(ep))r=ep->number?EAGAIN:EBUSY;
	else if(musb->gadget_active){
		sunxi_musb_select(musb,ep->number);
		if(value&&ep->number&&ep->direction_in&&sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR)&MUSB_TXCSR_FIFONOTEMPTY)
			r=EAGAIN;
		else if(!ep->number){
			if(value){
				sunxi_musb_ep0_stall_locked(musb);
				ep0_aborted=true;
			}else{
				csr=sunxi_musb_ep_readw(musb,MUSB_EP_CSR0);
				csr&=~(MUSB_CSR0_P_SENDSTALL|MUSB_CSR0_P_SENTSTALL);
				sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,csr);
			}
		}else if(ep->direction_in){
			csr=sunxi_musb_tx_preserve(sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR));
			if(value)csr=(csr|MUSB_TXCSR_P_SENDSTALL|MUSB_TXCSR_CLRDATATOG)&~MUSB_TXCSR_TXPKTRDY;
			else csr=(csr&~(MUSB_TXCSR_P_SENDSTALL|
				MUSB_TXCSR_P_SENTSTALL))|MUSB_TXCSR_CLRDATATOG;
			sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
		}else{
			csr=sunxi_musb_rx_preserve(sunxi_musb_ep_readw(musb,MUSB_EP_RXCSR));
			if(value)csr|=MUSB_RXCSR_P_SENDSTALL|MUSB_RXCSR_FLUSHFIFO|MUSB_RXCSR_CLRDATATOG;
			else csr=(csr&~(MUSB_RXCSR_P_SENDSTALL|
				MUSB_RXCSR_P_SENTSTALL))|MUSB_RXCSR_CLRDATATOG;
			sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,csr);
		}
	}
	if(!r){
		ep->ep.halted=value;
		if(!value){
			if(ep->direction_in)sunxi_musb_kick_in_locked(ep,&done,&tail);
			else if(ep->number)sunxi_musb_kick_out_locked(ep,&done,&tail);
		}
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	if(ep0_aborted)(void)usb_gadget_complete_delayed_status(&musb->gadget,ECONNRESET);
	return r;
}

static int sunxi_musb_ep_set_wedge_op(usb_ep*usb_ep){
	int r=sunxi_musb_ep_set_halt_op(usb_ep,true);
	if(!r)usb_ep->wedged=true;
	return r;
}

static int sunxi_musb_ep_fifo_status_op(usb_ep*usb_ep){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb*musb=ep?ep->controller:NULL;
	uintn_t flags;
	int count;
	if(unlikely(!musb))RET(EINVAL);
	if(ep->direction_in)RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&musb->lock);
	sunxi_musb_select(musb,ep->number);
	if(!ep->number)count=(sunxi_musb_ep_readw(musb,MUSB_EP_CSR0)&
		MUSB_CSR0_RXPKTRDY)?sunxi_musb_ep_readw(musb,MUSB_EP_COUNT0):0;
	else count=(sunxi_musb_ep_readw(musb,MUSB_EP_RXCSR)&
		MUSB_RXCSR_RXPKTRDY)?sunxi_musb_ep_readw(musb,MUSB_EP_RXCOUNT):0;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return count;
}

static void sunxi_musb_ep_fifo_flush_op(usb_ep*usb_ep){
	sunxi_musb_ep*ep=sunxi_musb_ep_from_usb(usb_ep);
	sunxi_musb*musb=ep?ep->controller:NULL;
	uintn_t flags;
	if(!musb)return;
	flags=spinlock_lock_irqsave(&musb->lock);
	sunxi_musb_flush_endpoint(musb,ep->number,ep->direction_in);
	ep->tx_pending=false;
	ep->packet_pending=0;
	spinlock_unlock_irqrestore(&musb->lock,flags);
}

const usb_ep_ops sunxi_musb_ep_ops={
	.enable=sunxi_musb_ep_enable_op,
	.disable=sunxi_musb_ep_disable_op,
	.alloc_request=sunxi_musb_ep_alloc_request_op,
	.free_request=sunxi_musb_ep_free_request_op,
	.queue=sunxi_musb_ep_queue_op,
	.dequeue=sunxi_musb_ep_dequeue_op,
	.set_halt=sunxi_musb_ep_set_halt_op,
	.set_wedge=sunxi_musb_ep_set_wedge_op,
	.fifo_status=sunxi_musb_ep_fifo_status_op,
	.fifo_flush=sunxi_musb_ep_fifo_flush_op,
};

static int sunxi_musb_ep0_enable_op(usb_ep*ep,const usb_endpoint_descriptor*desc,const usb_ss_endpoint_comp_descriptor*comp_desc){
	(void)ep;(void)desc;(void)comp_desc;
	RET(EINVAL);
}

static int sunxi_musb_ep0_disable_op(usb_ep*ep){
	(void)ep;
	RET(EINVAL);
}

const usb_ep_ops sunxi_musb_ep0_ops={
	.enable=sunxi_musb_ep0_enable_op,
	.disable=sunxi_musb_ep0_disable_op,
	.alloc_request=sunxi_musb_ep_alloc_request_op,
	.free_request=sunxi_musb_ep_free_request_op,
	.queue=sunxi_musb_ep_queue_op,
	.dequeue=sunxi_musb_ep_dequeue_op,
	.set_halt=sunxi_musb_ep_set_halt_op,
	.set_wedge=sunxi_musb_ep_set_wedge_op,
	.fifo_status=sunxi_musb_ep_fifo_status_op,
	.fifo_flush=sunxi_musb_ep_fifo_flush_op,
};

static int sunxi_musb_gadget_get_frame(usb_gadget*gadget){
	sunxi_musb*musb=gadget?gadget->controller_data:NULL;
	uintn_t flags;
	int frame;
	if(unlikely(!musb))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	frame=sunxi_musb_readw(musb,SUNXI_MUSB_FRAME)&SUNXI_MUSB_FRAME_MASK;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return frame;
}

static int sunxi_musb_gadget_wakeup(usb_gadget*gadget){
	sunxi_musb*musb=gadget?gadget->controller_data:NULL;
	uint8_t power;
	uintn_t flags;
	bool allowed;
	if(unlikely(!musb))RET(EINVAL);
	spinlock_lock(&gadget->state_lock);
	allowed=gadget->remote_wakeup&&gadget->suspended;
	spinlock_unlock(&gadget->state_lock);
	if(!allowed)RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(!musb->gadget_active){
		spinlock_unlock_irqrestore(&musb->lock,flags);
		RET(ENODEV);
	}
	power=sunxi_musb_readb(musb,SUNXI_MUSB_POWER);
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power|MUSB_POWER_RESUME);
	spinlock_unlock_irqrestore(&musb->lock,flags);
	msleep(10);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->gadget_active)
		sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&~MUSB_POWER_RESUME);
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return 0;
}

static int sunxi_musb_gadget_selfpowered(usb_gadget*gadget,bool enabled){
	(void)gadget;
	(void)enabled;
	return 0;
}

static int sunxi_musb_gadget_vbus_session(usb_gadget*gadget,bool active){
	(void)gadget;
	(void)active;
	return 0;
}

static int sunxi_musb_gadget_vbus_draw(usb_gadget*gadget,unsigned milliamps){
	(void)gadget;
	(void)milliamps;
	return 0;
}

static int sunxi_musb_gadget_pullup(usb_gadget*gadget,bool connected){
	sunxi_musb*musb=gadget?gadget->controller_data:NULL;
	uintn_t flags;
	uint8_t power;
	if(unlikely(!musb))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	musb->pullup_wanted=connected;
	if(musb->gadget_active){
		power=sunxi_musb_readb(musb,SUNXI_MUSB_POWER);
		if(connected&&musb->gadget_started)power|=MUSB_POWER_SOFTCONN;
		else power&=~MUSB_POWER_SOFTCONN;
		sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power);
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return 0;
}

static int sunxi_musb_gadget_udc_start(usb_gadget*gadget,usb_gadget_driver*driver){
	sunxi_musb*musb=gadget?gadget->controller_data:NULL;
	uintn_t flags;
	(void)driver;
	if(unlikely(!musb))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->removing){
		spinlock_unlock_irqrestore(&musb->lock,flags);
		RET(ENODEV);
	}
	musb->gadget_started=true;
	musb->gadget_event_blocked=false;
	musb->ep0.ep.maxpacket=SUNXI_MUSB_EP0_FIFO_BYTES;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return 0;
}

static int sunxi_musb_gadget_udc_stop(usb_gadget*gadget){
	sunxi_musb*musb=gadget?gadget->controller_data:NULL;
	sunxi_musb_request*done=NULL,*tail=NULL;
	uintn_t flags;
	if(unlikely(!musb))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	musb->gadget_started=false;
	musb->gadget_event_blocked=true;
	musb->pullup_wanted=false;
	if(musb->gadget_active)
		sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&~MUSB_POWER_SOFTCONN);
	sunxi_musb_gadget_flush_locked(musb);
	sunxi_musb_detach_all_locked(musb,ESHUTDOWN,&done,&tail);
	sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	return 0;
}

const usb_gadget_ops sunxi_musb_gadget_ops={
	.get_frame=sunxi_musb_gadget_get_frame,
	.wakeup=sunxi_musb_gadget_wakeup,
	.set_selfpowered=sunxi_musb_gadget_selfpowered,
	.vbus_session=sunxi_musb_gadget_vbus_session,
	.vbus_draw=sunxi_musb_gadget_vbus_draw,
	.pullup=sunxi_musb_gadget_pullup,
	.udc_start=sunxi_musb_gadget_udc_start,
	.udc_stop=sunxi_musb_gadget_udc_stop,
};

void sunxi_musb_ep0_stall_locked(sunxi_musb*musb){
	uint16_t csr=MUSB_CSR0_P_SENDSTALL;
	sunxi_musb_select(musb,0);
	if(musb->ep0_setup_pending||musb->ep0_status_waiting)csr|=MUSB_CSR0_P_SVDRXPKTRDY;
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,csr);
	sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
}

static int sunxi_musb_ep0_special(sunxi_musb*musb,const usb_ctrlrequest*setup,bool*handled){
	uint16_t value=usb_get_le16(&setup->wValue);
	uint16_t index=usb_get_le16(&setup->wIndex);
	uint16_t length=usb_get_le16(&setup->wLength);
	usb_device_state state;
	*handled=false;
	if((setup->bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD||setup->bRequest!=USB_REQ_SET_ADDRESS)return 0;
	spinlock_lock(&musb->gadget.state_lock);
	state=musb->gadget.state;
	spinlock_unlock(&musb->gadget.state_lock);
	if(
		setup->bRequestType!=(USB_DIR_OUT|USB_TYPE_STANDARD|USB_RECIP_DEVICE)||
		index||length||value>USB_MAX_ADDRESS||state==USB_STATE_CONFIGURED
	)
		RET(EINVAL);
	musb->pending_address=(uint8_t)value;
	musb->pending_address_valid=true;
	*handled=true;
	return 0;
}

static void sunxi_musb_handle_setup(sunxi_musb*musb,usb_ctrlrequest setup,unsigned generation){
	sunxi_musb_request*done=NULL,*tail=NULL;
	size_t response_length=0;
	bool handled=false,internal=false;
	uintn_t flags;
	int r;
	(void)usb_gadget_complete_delayed_status(&musb->gadget,ECONNRESET);
	r=sunxi_musb_ep0_special(musb,&setup,&handled);
	if(!r&&!handled)r=usb_gadget_dispatch_setup(
		&musb->gadget,&setup,musb->ep0_response,sizeof(musb->ep0_response),
		&response_length,&internal
	);
	if(handled)internal=true;
	flags=spinlock_lock_irqsave(&musb->lock);
	if(generation!=musb->ep0_generation||!musb->gadget_active||!musb->gadget_started||musb->removing){
		spinlock_unlock_irqrestore(&musb->lock,flags);
		return;
	}
	if(r==USB_GADGET_DELAYED_STATUS){
		if(musb->ep0_host_length)r=EINVAL;
		else{
			sunxi_musb_select(musb,0);
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY);
			musb->ep0_setup_pending=false;
			musb->ep0_delayed_status=true;
			musb->ep0_state=SUNXI_MUSB_EP0_STATUS_IN;
			r=0;
		}
	}
	if(r){
		sunxi_musb_detach_endpoint_locked(&musb->ep0,ECONNRESET,&done,&tail);
		sunxi_musb_ep0_stall_locked(musb);
		goto out;
	}
	if(!musb->ep0_host_length&&!musb->ep0_delayed_status){
		sunxi_musb_select(musb,0);
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY|MUSB_CSR0_P_DATAEND);
		musb->ep0_setup_pending=false;
		musb->ep0_dataend_pending=true;
		musb->ep0_state=SUNXI_MUSB_EP0_STATUS_IN;
	}else if(setup.bRequestType&USB_DIR_IN){
		musb->ep0_internal=internal;
		if(internal)musb->ep0_internal_length=MIN(response_length,musb->ep0_host_length);
		if(!internal&&!sunxi_musb_first_request(&musb->ep0)){
			r=EPROTO;
			sunxi_musb_ep0_stall_locked(musb);
		}else if((r=sunxi_musb_ep0_load_in_locked(musb,&done,&tail))!=0)
			sunxi_musb_ep0_stall_locked(musb);
	}else{
		if(internal){
			r=EINVAL;
			sunxi_musb_ep0_stall_locked(musb);
		}
		else{
			sunxi_musb_select(musb,0);
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY);
			musb->ep0_setup_pending=false;
			sunxi_musb_ep0_kick_out_locked(musb,&done,&tail);
		}
	}
out:
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	sunxi_musb_ep0_start_status(musb);
}

void sunxi_musb_ep0_interrupt(sunxi_musb*musb,uint64_t role_generation){
	sunxi_musb_request*done=NULL,*tail=NULL;
	usb_ctrlrequest setup;
	uint16_t csr,count=0;
	unsigned generation=0;
	uintn_t flags;
	bool delayed_cancel=false,dispatch=false,delayed_complete=false,lost_reset=false,status_complete=false;
	flags=spinlock_lock_irqsave(&musb->lock);
	if(!sunxi_musb_gadget_generation_current(musb,role_generation)||
	   musb->gadget_event_blocked){
		spinlock_unlock_irqrestore(&musb->lock,flags);
		return;
	}
	sunxi_musb_select(musb,0);
	csr=sunxi_musb_ep_readw(musb,MUSB_EP_CSR0);
	if(csr&MUSB_CSR0_P_SENTSTALL){
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
		musb->ep0.ep.halted=false;
	}
	if(csr&MUSB_CSR0_P_SETUPEND){
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDSETUPEND);
		sunxi_musb_detach_endpoint_locked(&musb->ep0,ECONNRESET,&done,&tail);
		sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
		delayed_cancel=true;
		csr=sunxi_musb_ep_readw(musb,MUSB_EP_CSR0);
	}
	if(csr&MUSB_CSR0_RXPKTRDY)
		count=sunxi_musb_ep_readw(musb,MUSB_EP_COUNT0);
	if(
		musb->ep0_state==SUNXI_MUSB_EP0_STATUS_OUT&&musb->ep0_dataend_pending&&
		!(csr&MUSB_CSR0_P_DATAEND)
	){
		sunxi_musb_request*request=sunxi_musb_first_request(&musb->ep0);
		musb->ep0_transferred+=musb->ep0.packet_pending;
		if(request)request->request.actual+=musb->ep0.packet_pending;
		musb->ep0.packet_pending=0;
		musb->ep0.tx_pending=false;
		sunxi_musb_ep0_finish_status_locked(musb,&done,&tail,&delayed_complete);
		status_complete=true;
	}else if(
		musb->ep0_state==SUNXI_MUSB_EP0_STATUS_IN&&musb->ep0_dataend_pending&&
		!(csr&MUSB_CSR0_P_DATAEND)
	){
		sunxi_musb_ep0_finish_status_locked(musb,&done,&tail,&delayed_complete);
		status_complete=true;
	}
	if((csr&MUSB_CSR0_RXPKTRDY)&&count==sizeof(setup)&&musb->ep0_state==SUNXI_MUSB_EP0_SETUP){
		sunxi_musb_fifo_read(musb,0,&setup,sizeof(setup));
		/* Some MUSB integrations can lose the RESET interrupt. */
		if(musb->gadget.speed==USB_SPEED_UNKNOWN){
			musb->gadget_event_blocked=true;
			sunxi_musb_detach_all_locked(musb,ECONNRESET,&done,&tail);
			sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,0);
			musb->gadget.speed=(sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&MUSB_POWER_HSMODE)?USB_SPEED_HIGH:USB_SPEED_FULL;
			musb->ep0.ep.halted=false;
			musb->ep0.ep.wedged=false;
			for(unsigned i=0;i<musb->gadget_ep_count;i++){
				musb->gadget_eps[i].ep.halted=false;
				musb->gadget_eps[i].ep.wedged=false;
			}
			lost_reset=true;
		}
		musb->ep0_setup=setup;
		musb->ep0_host_length=usb_get_le16(&setup.wLength);
		musb->ep0_transferred=0;
		musb->ep0_internal_length=0;
		musb->ep0_internal=false;
		musb->ep0_delayed_status=false;
		musb->ep0_setup_pending=true;
		musb->ep0_status_waiting=false;
		musb->ep0_dataend_pending=false;
		musb->pending_address_valid=false;
		musb->ep0_state=musb->ep0_host_length?
			((setup.bRequestType&USB_DIR_IN)?SUNXI_MUSB_EP0_DATA_IN:
			SUNXI_MUSB_EP0_DATA_OUT):SUNXI_MUSB_EP0_STATUS_IN;
		generation=++musb->ep0_generation;
		dispatch=true;
	}else if(!status_complete&&(csr&MUSB_CSR0_RXPKTRDY)&&musb->ep0_state==SUNXI_MUSB_EP0_SETUP){
		if(count)sunxi_musb_fifo_read(musb,0,NULL,count);
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY|MUSB_CSR0_P_SENDSTALL);
		sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
	}else if(status_complete&&(csr&MUSB_CSR0_RXPKTRDY)){
		if(count)sunxi_musb_fifo_read(musb,0,NULL,count);
		if(count){
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY|MUSB_CSR0_P_SENDSTALL);
			sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
		}else sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_P_SVDRXPKTRDY);
	}else if(musb->ep0_state==SUNXI_MUSB_EP0_DATA_IN&&musb->ep0.tx_pending&&!(csr&MUSB_CSR0_TXPKTRDY)){
		sunxi_musb_request*request=sunxi_musb_first_request(&musb->ep0);
		musb->ep0_transferred+=musb->ep0.packet_pending;
		if(request)request->request.actual+=musb->ep0.packet_pending;
		musb->ep0.packet_pending=0;
		musb->ep0.tx_pending=false;
		if(sunxi_musb_ep0_load_in_locked(musb,&done,&tail)!=0)
			sunxi_musb_ep0_stall_locked(musb);
	}else if(musb->ep0_state==SUNXI_MUSB_EP0_DATA_OUT)
		sunxi_musb_ep0_kick_out_locked(musb,&done,&tail);
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	sunxi_musb_ep0_start_status(musb);
	if(delayed_cancel)(void)usb_gadget_complete_delayed_status(&musb->gadget,ECONNRESET);
	if(lost_reset){
		usb_gadget_udc_reset(&musb->gadget);
		flags=spinlock_lock_irqsave(&musb->lock);
		if(musb->gadget_active&&musb->ep0_state!=SUNXI_MUSB_EP0_DISCONNECTED)
			musb->gadget_event_blocked=false;
		spinlock_unlock_irqrestore(&musb->lock,flags);
	}
	if(delayed_complete)(void)usb_gadget_complete_delayed_status(&musb->gadget,0);
	if(dispatch)sunxi_musb_handle_setup(musb,setup,generation);
}

void sunxi_musb_tx_interrupt_locked(sunxi_musb_ep*ep,sunxi_musb_request**done,sunxi_musb_request**tail){
	sunxi_musb*musb=ep->controller;
	sunxi_musb_request*request=sunxi_musb_first_request(ep);
	uint16_t csr;
	int status=0;
	if(!ep->configured)return;
	sunxi_musb_select(musb,ep->number);
	csr=sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR);
	if(csr&MUSB_TXCSR_P_SENTSTALL)status=EPIPE;
	else if(csr&MUSB_TXCSR_P_INCOMPTX)status=EILSEQ;
	if(csr&(MUSB_TXCSR_P_SENTSTALL|MUSB_TXCSR_P_UNDERRUN|MUSB_TXCSR_P_INCOMPTX)){
		csr=sunxi_musb_tx_preserve(csr)&~(MUSB_TXCSR_P_SENTSTALL|
			MUSB_TXCSR_P_UNDERRUN|MUSB_TXCSR_P_INCOMPTX);
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
	}
	if(!request||!ep->tx_pending)return;
	request->request.actual+=ep->packet_pending;
	ep->packet_pending=0;
	ep->tx_pending=false;
	if(
		status||(
			request->request.actual==request->request.length&&
			(!request->request.zero||request->zero_sent||request->request.length%ep->ep.maxpacket)
		)
	)
		sunxi_musb_detach_request_locked(ep,request,status,done,tail);
	sunxi_musb_kick_in_locked(ep,done,tail);
}
