#define TAG "sunxi-musb-gadget"
#include"gadget-controller.h"

void sunxi_musb_gadget_flush_locked(sunxi_musb*musb){
	if(unlikely(!musb||!musb->cfg))return;
	for(unsigned endpoint=1;endpoint<musb->cfg->num_eps;endpoint++){
		sunxi_musb_flush_endpoint(musb,endpoint,true);
		sunxi_musb_flush_endpoint(musb,endpoint,false);
	}
	sunxi_musb_flush_endpoint(musb,0,false);
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
	sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,0);
}

void sunxi_musb_gadget_interrupt(
	sunxi_musb*musb,uint8_t intrusb,uint16_t intrtx,uint16_t intrrx,
	uint64_t generation
){
	sunxi_musb_request*done=NULL,*tail=NULL;
	usb_speed reset_speed=USB_SPEED_UNKNOWN;
	unsigned callbacks=0;
	uintn_t flags;
	if(unlikely(!musb))return;
	if(intrusb&MUSB_INTR_DISCONNECT){
		flags=spinlock_lock_irqsave(&musb->lock);
		if(sunxi_musb_gadget_generation_current(musb,generation)){
			musb->gadget_event_blocked=true;
			sunxi_musb_detach_all_locked(musb,ESHUTDOWN,&done,&tail);
			sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_DISCONNECTED);
			musb->gadget.speed=USB_SPEED_UNKNOWN;
			callbacks|=BIT(1);
		}
		spinlock_unlock_irqrestore(&musb->lock,flags);
	}
	if(intrusb&MUSB_INTR_RESET){
		flags=spinlock_lock_irqsave(&musb->lock);
		if(sunxi_musb_gadget_generation_current(musb,generation)){
			musb->gadget_event_blocked=true;
			sunxi_musb_detach_all_locked(musb,ECONNRESET,&done,&tail);
			sunxi_musb_select(musb,0);
			sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,0);
			reset_speed=(sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&MUSB_POWER_HSMODE)?USB_SPEED_HIGH:USB_SPEED_FULL;
			musb->gadget.speed=reset_speed;
			sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
			musb->ep0.ep.halted=false;
			musb->ep0.ep.wedged=false;
			for(unsigned i=0;i<musb->gadget_ep_count;i++){
				musb->gadget_eps[i].ep.halted=false;
				musb->gadget_eps[i].ep.wedged=false;
			}
			callbacks|=BIT(0);
		}
		spinlock_unlock_irqrestore(&musb->lock,flags);
	}
	if((intrtx&BIT(0))&&!(intrusb&MUSB_INTR_RESET))
		sunxi_musb_ep0_interrupt(musb,generation);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(sunxi_musb_gadget_generation_current(musb,generation)&&
	   !musb->gadget_event_blocked){
		for(unsigned i=0;i<musb->gadget_ep_count;i++){
			sunxi_musb_ep*ep=&musb->gadget_eps[i];
			if(ep->direction_in){
				if(intrtx&BIT(ep->number))sunxi_musb_tx_interrupt_locked(ep,&done,&tail);
			}else if(intrrx&BIT(ep->number))sunxi_musb_kick_out_locked(ep,&done,&tail);
		}
		if(intrusb&MUSB_INTR_SUSPEND)callbacks|=BIT(2);
		if(intrusb&MUSB_INTR_RESUME)callbacks|=BIT(3);
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	if(callbacks&BIT(3))usb_gadget_udc_resume(&musb->gadget);
	if(callbacks&BIT(2))usb_gadget_udc_suspend(&musb->gadget);
	if(callbacks&BIT(1))usb_gadget_udc_disconnect(&musb->gadget);
	if(callbacks&BIT(0)){
		spinlock_lock(&musb->gadget.state_lock);
		musb->gadget.speed=reset_speed;
		spinlock_unlock(&musb->gadget.state_lock);
		usb_gadget_udc_reset(&musb->gadget);
	}
	if(callbacks&(BIT(0)|BIT(1))){
		flags=spinlock_lock_irqsave(&musb->lock);
		if(musb->gadget_active)musb->gadget_event_blocked=false;
		spinlock_unlock_irqrestore(&musb->lock,flags);
	}
}

int sunxi_musb_gadget_activate(sunxi_musb*musb){
	uint16_t txe=BIT(0),rxe=0;
	uint8_t power;
	uintn_t flags;
	int r;
	if(unlikely(!musb||!musb->gadget_registered))RET(EINVAL);
	if((r=sunxi_musb_configure_fifos(musb))!=0)return r;
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->gadget_active){
		spinlock_unlock_irqrestore(&musb->lock,flags);
		return 0;
	}
	musb->gadget_generation++;
	musb->gadget_active=true;
	musb->gadget_event_blocked=false;
	sunxi_musb_gadget_flush_locked(musb);
	sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_SETUP);
	musb->ep0.ep.maxpacket=SUNXI_MUSB_EP0_FIFO_BYTES;
	sunxi_musb_select(musb,0);
	sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,0);
	for(unsigned i=0;i<musb->gadget_ep_count;i++){
		sunxi_musb_ep*ep=&musb->gadget_eps[i];
		if(!ep->configured)continue;
		(void)sunxi_musb_configure_endpoint_locked(ep);
		if(ep->direction_in)txe|=BIT(ep->number);else rxe|=BIT(ep->number);
	}
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,txe);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,rxe);
	sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSBE,MUSB_INTR_SUSPEND|MUSB_INTR_RESUME|MUSB_INTR_RESET|MUSB_INTR_CONNECT|MUSB_INTR_DISCONNECT);
	power=MUSB_POWER_HSENAB|MUSB_POWER_ENSUSPEND|MUSB_POWER_ISOUPDATE;
	if(musb->gadget_started&&musb->pullup_wanted)power|=MUSB_POWER_SOFTCONN;
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power);
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return 0;
}

int sunxi_musb_gadget_deactivate(sunxi_musb*musb,int status){
	sunxi_musb_request*done=NULL,*tail=NULL;
	uintn_t flags;
	bool notify=false;
	if(unlikely(!musb))RET(EINVAL);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->gadget_active){
		musb->gadget_event_blocked=true;
		musb->gadget_generation++;
		musb->pending_gadget_usb=0;
		musb->pending_gadget_tx=0;
		musb->pending_gadget_rx=0;
		sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSBE,0);
		sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,0);
		sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,0);
		sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&~MUSB_POWER_SOFTCONN);
		sunxi_musb_gadget_flush_locked(musb);
		sunxi_musb_detach_all_locked(musb,status,&done,&tail);
		musb->gadget_active=false;
		sunxi_musb_ep0_abort_locked(musb,SUNXI_MUSB_EP0_DISCONNECTED);
		notify=musb->gadget.speed!=USB_SPEED_UNKNOWN;
		musb->gadget.speed=USB_SPEED_UNKNOWN;
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_finish_requests(done);
	if(notify)usb_gadget_udc_disconnect(&musb->gadget);
	return 0;
}

int sunxi_musb_gadget_register(sunxi_musb*musb){
	usb_ep*previous=NULL;
	int n,r;
	if(unlikely(!musb||!musb->cfg||musb->cfg->num_eps<2U||musb->cfg->num_eps>SUNXI_MUSB_MAX_EPS))RET(EINVAL);
	musb->ep0=(sunxi_musb_ep){
		.controller=musb,
		.number=0,
		.requests=list_queue_initiator,
		.ep={
			.name="ep0",
			.ops=&sunxi_musb_ep0_ops,
			.maxpacket_limit=SUNXI_MUSB_EP0_FIFO_BYTES,
			.caps={
				.type_control=true,
				.dir_in=true,
				.dir_out=true,
			},
		},
	};
	musb->gadget_ep_count=0;
	for(unsigned endpoint=1;endpoint<musb->cfg->num_eps;endpoint++)
		for(unsigned direction=0;direction<2U;direction++){
			sunxi_musb_ep*ep=&musb->gadget_eps[musb->gadget_ep_count++];
			*ep=(sunxi_musb_ep){
				.controller=musb,
				.number=endpoint,
				.direction_in=direction!=0,
				.requests=list_queue_initiator,
				.ep={
					.ops=&sunxi_musb_ep_ops,
					.address=(uint8_t)(endpoint|(direction?USB_DIR_IN:0)),
					.maxpacket_limit=SUNXI_MUSB_FIFO_BYTES,
					.caps={
						.type_iso=true,
						.type_bulk=true,
						.type_int=true,
						.dir_in=direction!=0,
						.dir_out=direction==0,
					},
				},
			};
			n=snprintf(ep->name,sizeof(ep->name),"ep%u%s",endpoint,direction?"in":"out");
			if(n<0||(size_t)n>=sizeof(ep->name))RET(EOVERFLOW);
			ep->ep.name=ep->name;
			if(previous)previous->next=&ep->ep;
			previous=&ep->ep;
		}
	musb->gadget=(usb_gadget){
		.name=musb->dev->id,
		.ops=&sunxi_musb_gadget_ops,
		.ep0=&musb->ep0.ep,
		.endpoints=&musb->gadget_eps[0].ep,
		.max_speed=USB_SPEED_HIGH,
		.controller_data=musb,
	};
	if((r=usb_add_gadget_udc(musb->dev,&musb->gadget))!=0)return r;
	musb->gadget_registered=true;
	return 0;
}

int sunxi_musb_gadget_unregister(sunxi_musb*musb){
	int r;
	if(unlikely(!musb))RET(EINVAL);
	if(!musb->gadget_registered)return 0;
	if((r=sunxi_musb_gadget_deactivate(musb,ESHUTDOWN))!=0)return r;
	if((r=usb_del_gadget_udc(&musb->gadget))!=0)return r;
	musb->gadget_registered=false;
	return 0;
}
