#define TAG "sunxi-musb-host"
#include"host-controller.h"

static int sunxi_musb_data_out(
	sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state,
	const sunxi_musb_deadline*deadline,unsigned hardware,unsigned target,unsigned packet
){
	size_t offset=0,length;
	bool first=true,zlp=urb->transfer_buffer_length&&
		(urb->transfer_flags&USB_ZERO_PACKET)&&
		urb->transfer_buffer_length%packet==0;
	int r;
	while(first||offset<urb->transfer_buffer_length||zlp){
		first=false;
		length=MIN((size_t)packet,urb->transfer_buffer_length-offset);
		r=sunxi_musb_tx_packet(musb,urb,deadline,hardware,length?(const uint8_t*)urb->transfer_buffer+offset:NULL,length,NULL);
		if(r){
			sunxi_musb_abort_data(musb,hardware,false);
			return r;
		}
		offset+=length;
		urb->actual_length=offset;
		sunxi_musb_save_toggle(musb,state,hardware,target,false);
		if(!length)zlp=false;
	}
	return 0;
}

static int sunxi_musb_data_in(
	sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state,
	const sunxi_musb_deadline*deadline,unsigned hardware,unsigned target,unsigned packet
){
	size_t offset=0,actual;
	bool first=true;
	int r;
	while(first||offset<urb->transfer_buffer_length){
		first=false;
		r=sunxi_musb_rx_packet(
			musb,urb,deadline,hardware,
			urb->transfer_buffer?(uint8_t*)urb->transfer_buffer+offset:NULL,
			urb->transfer_buffer_length-offset,&actual,false
		);
		if(r){
			sunxi_musb_abort_data(musb,hardware,true);
			return r;
		}
		offset+=actual;
		urb->actual_length=offset;
		sunxi_musb_save_toggle(musb,state,hardware,target,true);
		if(actual<packet)break;
	}
	return 0;
}

static int sunxi_musb_frame_wait(sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,unsigned target){
	while(true){
		unsigned current=sunxi_musb_readw(musb,SUNXI_MUSB_FRAME)&
			SUNXI_MUSB_FRAME_MASK;
		unsigned delta=(target-current)&SUNXI_MUSB_FRAME_MASK;
		uintn_t flags;
		bool connected;
		if(!delta)return 0;
		if(delta>(SUNXI_MUSB_FRAME_MASK+1U)/2U)return EXDEV;
		if(usb_urb_cancelled(urb))return ECANCELED;
		if(!sunxi_musb_deadline_remaining(deadline))return ETIMEDOUT;
		flags=spinlock_lock_irqsave(&musb->lock);
		connected=musb->port_connected;
		spinlock_unlock_irqrestore(&musb->lock,flags);
		if(!connected)return ENODEV;
		usb_hcd_wait_event(&musb->hcd,1);
	}
}

static bool sunxi_musb_iso_fatal(sunxi_musb*musb,int status){
	uintn_t flags;
	bool active;
	if(status==ECANCELED||status==ENODEV||status==EIO||status==ETIMEDOUT)return true;
	flags=spinlock_lock_irqsave(&musb->lock);
	active=musb->host_running&&musb->port_connected;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	return !active;
}

static int sunxi_musb_iso_transfer(
	sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state,bool in,
	unsigned hardware,unsigned target,unsigned packet,unsigned mult,uint16_t maxp
){
	sunxi_musb_deadline deadline=sunxi_musb_deadline_start(urb);
	unsigned frame=sunxi_musb_readw(musb,SUNXI_MUSB_FRAME)&
		SUNXI_MUSB_FRAME_MASK;
	int r=0;
	(void)mult;
	if(urb->transfer_flags&USB_ISO_ASAP)
		urb->start_frame=frame=(frame+1U)&SUNXI_MUSB_FRAME_MASK;
	else frame=urb->start_frame&SUNXI_MUSB_FRAME_MASK;
	if((r=sunxi_musb_frame_wait(musb,urb,&deadline,frame))!=0)return r;
	if((r=sunxi_musb_program_data_endpoint(musb,urb,state,hardware,target,packet,maxp,in))!=0)return r;
	for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*descriptor=&urb->iso_frame_desc[i];
		size_t actual=0;
		if(in)r=sunxi_musb_rx_packet(
			musb,urb,&deadline,hardware,
			descriptor->length?(uint8_t*)urb->transfer_buffer+descriptor->offset:NULL,
			descriptor->length,&actual,true
		);
		else r=sunxi_musb_tx_packet(
			musb,urb,&deadline,hardware,
			descriptor->length?(const uint8_t*)urb->transfer_buffer+descriptor->offset:NULL,
			descriptor->length,NULL
		);
		descriptor->actual_length=in?actual:(r?0:descriptor->length);
		descriptor->status=r;
		if(r){
			sunxi_musb_abort_data(musb,hardware,in);
			if(sunxi_musb_iso_fatal(musb,r))return r;
			if(
				i+1U<urb->number_of_packets&&
				(r=sunxi_musb_program_data_endpoint(
					musb,urb,state,hardware,target,packet,maxp,in
				))!=0
			)return r;
		}
	}
	return 0;
}

static int sunxi_musb_submit_urb(usb_hcd*hcd,usb_urb*urb){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	sunxi_musb_device_state*state;
	sunxi_musb_deadline deadline;
	unsigned target,hardware,packet,mult;
	uint16_t maxp;
	bool in;
	int r;
	if(unlikely(!musb||!urb||!urb->dev||!musb->host_running||!musb->cfg||musb->cfg->num_eps<2U))RET(ENODEV);
	if(unlikely(!(state=sunxi_musb_device_state_get(urb->dev,true))))RET(ENOMEM);
	if(urb->type==USB_TRANSFER_CONTROL)
		return sunxi_musb_control_transfer(musb,urb,state);
	if(urb->type!=USB_TRANSFER_BULK&&urb->type!=USB_TRANSFER_INTERRUPT&&urb->type!=USB_TRANSFER_ISOCHRONOUS)RET(ENOTSUP);
	if((r=sunxi_musb_endpoint_parameters(musb,urb,&target,&packet,&mult,&maxp))!=0)
		return r;
	hardware=sunxi_musb_hardware_endpoint(musb,target);
	in=!!(urb->endpoint_address&USB_DIR_IN);
	if(urb->type==USB_TRANSFER_ISOCHRONOUS)
		return sunxi_musb_iso_transfer(musb,urb,state,in,hardware,target,packet,mult,maxp);
	if((r=sunxi_musb_program_data_endpoint(musb,urb,state,hardware,target,packet,maxp,in))!=0)return r;
	deadline=sunxi_musb_deadline_start(urb);
	if(in)
		return sunxi_musb_data_in(musb,urb,state,&deadline,hardware,target,packet);
	return sunxi_musb_data_out(musb,urb,state,&deadline,hardware,target,packet);
}

static int sunxi_musb_root_link(sunxi_musb*musb,usb_speed*speed){
	uint8_t power=sunxi_musb_readb(musb,SUNXI_MUSB_POWER);
	uint8_t devctl=sunxi_musb_readb(musb,SUNXI_MUSB_DEVCTL);
	usb_speed detected;
	if(!(devctl&MUSB_DEVCTL_HM))RET(ENODEV);
	if(power&MUSB_POWER_HSMODE)detected=USB_SPEED_HIGH;
	else if(devctl&MUSB_DEVCTL_LSDEV)detected=USB_SPEED_LOW;
	else if(devctl&MUSB_DEVCTL_FSDEV)detected=USB_SPEED_FULL;
	else RET(ENODEV);
	if(speed)*speed=detected;
	return 0;
}

static int sunxi_musb_reset_root_port(sunxi_musb*musb,usb_speed*speed){
	uint8_t power;
	uintn_t flags;
	bool connected;
	int squelch_r,restore_r,link_r;
	flags=spinlock_lock_irqsave(&musb->lock);
	connected=musb->port_connected&&musb->host_running;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	if(!connected)RET(ENODEV);
	squelch_r=0;
	if(musb->usb_phy)squelch_r=sunxi_usb2_phy_set_squelch(musb->usb_phy,false);
	power=sunxi_musb_readb(musb,SUNXI_MUSB_POWER);
	power&=~(MUSB_POWER_RESUME|MUSB_POWER_SUSPENDM);
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power|MUSB_POWER_RESET);
	usb_hcd_delay_ms(SUNXI_MUSB_RESET_HOLD_MS);
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power&~MUSB_POWER_RESET);
	usb_hcd_delay_ms(SUNXI_MUSB_RESET_RECOVERY_MS);
	restore_r=0;
	if(musb->usb_phy)restore_r=sunxi_usb2_phy_set_squelch(musb->usb_phy,true);
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->host_running)link_r=sunxi_musb_root_link(musb,speed);
	else link_r=ENODEV;
	connected=!link_r;
	musb->port_connected=connected;
	musb->port_change=!connected;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	if(squelch_r&&squelch_r!=ENOTSUP)return squelch_r;
	if(restore_r&&restore_r!=ENOTSUP)return restore_r;
	return link_r;
}

static int sunxi_musb_reset_device(usb_hcd*hcd,usb_device*udev){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	sunxi_musb_device_state*state;
	if(unlikely(!musb||!udev||!musb->host_running))RET(EINVAL);
	if(!udev->parent)CHKRET(sunxi_musb_reset_root_port(musb,NULL));
	if(unlikely(!(state=sunxi_musb_device_state_get(udev,true))))RET(ENOMEM);
	memzero(state,sizeof(*state));
	return 0;
}

static int sunxi_musb_configure_hub(usb_hcd*hcd,usb_device*udev,unsigned ports,unsigned tt_think_time,bool multi_tt){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	sunxi_musb_device_state*state;
	if(unlikely(!musb||!udev||!ports||ports>31U||tt_think_time>3U))
		RET(EINVAL);
	if(unlikely(!(state=sunxi_musb_device_state_get(udev,true))))RET(ENOMEM);
	state->hub_ports=ports;
	state->tt_think_time=tt_think_time;
	state->multi_tt=multi_tt;
	return 0;
}

static void sunxi_musb_free_device(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data);
	udev->hcd_data=NULL;
}

static int sunxi_musb_scan_ports(usb_hcd*hcd){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	usb_device*existing,*udev=NULL;
	usb_speed speed;
	uintn_t flags;
	bool connected,changed;
	int r;
	if(unlikely(!musb||!musb->host_running||!hcd->bus.registered))RET(ENODEV);
	flags=spinlock_lock_irqsave(&musb->lock);
	connected=musb->port_connected;
	changed=musb->port_change;
	musb->port_change=false;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	existing=usb_find_port_device(&hcd->bus,NULL,SUNXI_MUSB_ROOT_PORT);
	if(existing&&connected&&!changed){
		usb_put_device(existing);
		return 0;
	}
	if(existing){
		r=usb_unregister_device(existing);
		usb_put_device(existing);
		if(r){
			flags=spinlock_lock_irqsave(&musb->lock);
			musb->port_change=true;
			spinlock_unlock_irqrestore(&musb->lock,flags);
			return r;
		}
	}
	if(!connected)return 0;
	if((r=sunxi_musb_reset_root_port(musb,&speed))!=0)return r;
	r=usb_enumerate_device(hcd,NULL,SUNXI_MUSB_ROOT_PORT,speed,&udev);
	return r;
}

static int sunxi_musb_hcd_start(usb_hcd*hcd){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	uint16_t mask;
	uint8_t devctl;
	uintn_t flags;
	int r;
	if(unlikely(!musb||!musb->base||!musb->resources_ready||musb->removing))
		RET(ENODEV);
	if((r=sunxi_musb_configure_fifos(musb))!=0)return r;
	mask=(uint16_t)((1U<<musb->cfg->num_eps)-1U);
	sunxi_musb_clear_pending(musb,UINT16_MAX,UINT16_MAX,UINT8_MAX);
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,MUSB_POWER_HSENAB|MUSB_POWER_ENSUSPEND|MUSB_POWER_ISOUPDATE);
	flags=spinlock_lock_irqsave(&musb->lock);
	musb->host_running=true;
	musb->port_connected=false;
	musb->port_change=true;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,mask);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,mask&~BIT(0));
	sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSBE,SUNXI_MUSB_HOST_BUS_INTERRUPTS);
	devctl=sunxi_musb_readb(musb,SUNXI_MUSB_DEVCTL);
	sunxi_musb_writeb(musb,SUNXI_MUSB_DEVCTL,devctl|MUSB_DEVCTL_SESSION);
	return 0;
}

static void sunxi_musb_hcd_stop(usb_hcd*hcd){
	sunxi_musb*musb=hcd?hcd->data:NULL;
	uint8_t devctl,power;
	uintn_t flags;
	if(!musb)return;
	sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSBE,0);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,0);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,0);
	devctl=sunxi_musb_readb(musb,SUNXI_MUSB_DEVCTL);
	sunxi_musb_writeb(musb,SUNXI_MUSB_DEVCTL,devctl&~MUSB_DEVCTL_SESSION);
	power=sunxi_musb_readb(musb,SUNXI_MUSB_POWER);
	sunxi_musb_writeb(musb,SUNXI_MUSB_POWER,power&~(MUSB_POWER_RESET|MUSB_POWER_RESUME|MUSB_POWER_SUSPENDM));
	for(unsigned endpoint=0;musb->cfg&&endpoint<musb->cfg->num_eps;endpoint++){
		if(!endpoint)sunxi_musb_abort_ep0(musb);
		else{
			sunxi_musb_flush_endpoint(musb,endpoint,true);
			sunxi_musb_flush_endpoint(musb,endpoint,false);
		}
	}
	sunxi_musb_clear_pending(musb,UINT16_MAX,UINT16_MAX,UINT8_MAX);
	flags=spinlock_lock_irqsave(&musb->lock);
	musb->host_running=false;
	musb->port_connected=false;
	musb->port_change=true;
	spinlock_unlock_irqrestore(&musb->lock,flags);
}

static const usb_hcd_ops sunxi_musb_hcd_ops={
	.start=sunxi_musb_hcd_start,
	.stop=sunxi_musb_hcd_stop,
	.submit_urb=sunxi_musb_submit_urb,
	.reset_device=sunxi_musb_reset_device,
	.configure_hub=sunxi_musb_configure_hub,
	.scan_ports=sunxi_musb_scan_ports,
	.free_device=sunxi_musb_free_device,
};

int sunxi_musb_host_activate(sunxi_musb*musb){
	int n,r;
	if(unlikely(!musb||!musb->dev||!musb->cfg))RET(EINVAL);
	if(musb->hcd_registered)return 0;
	musb->hcd.ops=&sunxi_musb_hcd_ops;
	musb->hcd.dev=musb->dev;
	musb->hcd.data=musb;
	n=snprintf(musb->hcd.bus.name,sizeof(musb->hcd.bus.name),"%s-host",musb->dev->id);
	if(n<0||(size_t)n>=sizeof(musb->hcd.bus.name))RET(EOVERFLOW);
	if((r=usb_register_hcd(&musb->hcd))!=0)return r;
	musb->hcd_registered=true;
	return 0;
}

int sunxi_musb_host_deactivate(sunxi_musb*musb){
	int r;
	if(unlikely(!musb))RET(EINVAL);
	if(!musb->hcd_registered){
		if(musb->host_running)sunxi_musb_hcd_stop(&musb->hcd);
		return 0;
	}
	if((r=usb_unregister_hcd(&musb->hcd))!=0)return r;
	musb->hcd_registered=false;
	return 0;
}

void sunxi_musb_host_interrupt(sunxi_musb*musb,uint8_t intrusb,uint16_t intrtx,uint16_t intrrx){
	uintn_t flags;
	bool notify=false,change=false;
	(void)intrtx;(void)intrrx;
	if(unlikely(!musb))return;
	flags=spinlock_lock_irqsave(&musb->lock);
	if(musb->host_running){
		if(intrusb&MUSB_INTR_CONNECT){
			musb->port_connected=true;
			musb->port_change=true;
			notify=true;
			change=true;
		}
		if((intrusb&MUSB_INTR_DISCONNECT)&&!(sunxi_musb_readb(musb,SUNXI_MUSB_POWER)&MUSB_POWER_RESET)){
			musb->port_connected=false;
			musb->port_change=true;
			notify=true;
			change=true;
		}
		if(intrusb&(MUSB_INTR_VBUSERROR|MUSB_INTR_BABBLE)){
			musb->port_connected=false;
			musb->port_change=true;
			notify=true;
			change=true;
		}
		if(intrusb&(MUSB_INTR_SUSPEND|MUSB_INTR_RESUME))notify=true;
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	if(notify&&musb->hcd_registered)usb_hcd_notify_event(&musb->hcd,change);
}
