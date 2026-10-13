/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Polling PIO host support for the Allwinner MUSB wrapper
 */

#define TAG "sunxi-musb-host"
#include"host-controller.h"

sunxi_musb_device_state*sunxi_musb_device_state_get(usb_device*udev,bool allocate){
	sunxi_musb_device_state*state;
	if(!udev)return NULL;
	if((state=udev->hcd_data)||!allocate)return state;
	if(unlikely(!(state=zalloc(sizeof(*state)))))return NULL;
	udev->hcd_data=state;
	return state;
}

sunxi_musb_deadline sunxi_musb_deadline_start(const usb_urb*urb){
	uint64_t now=timer_read_milliseconds();
	uint64_t timeout=urb&&urb->timeout_ms?urb->timeout_ms:
		USB_DEFAULT_TIMEOUT_MS;
	return (sunxi_musb_deadline){
		.expires=timeout>UINT64_MAX-now?UINT64_MAX:now+timeout,
	};
}

unsigned sunxi_musb_deadline_remaining(const sunxi_musb_deadline*deadline){
	uint64_t now,remaining;
	if(unlikely(!deadline))return 0;
	now=timer_read_milliseconds();
	if(now>=deadline->expires)return 0;
	remaining=deadline->expires-now;
	return remaining>UINT_MAX?UINT_MAX:(unsigned)remaining;
}

int sunxi_musb_bus_result(sunxi_musb*musb,uint8_t status){
	if(status&(MUSB_INTR_DISCONNECT|MUSB_INTR_VBUSERROR|MUSB_INTR_BABBLE)){
		uintn_t flags=spinlock_lock_irqsave(&musb->lock);
		musb->port_connected=false;
		musb->port_change=true;
		spinlock_unlock_irqrestore(&musb->lock,flags);
	}
	if(status&MUSB_INTR_DISCONNECT)return ENODEV;
	if(status&MUSB_INTR_VBUSERROR)return EIO;
	if(status&MUSB_INTR_BABBLE)return EOVERFLOW;
	return 0;
}

int sunxi_musb_wait(sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,uint16_t tx,uint16_t rx,uint8_t*bus_status){
	uint8_t bus=0;
	unsigned remaining=sunxi_musb_deadline_remaining(deadline);
	int r;
	if(unlikely(usb_urb_cancelled(urb)))return ECANCELED;
	if(!remaining)return ETIMEDOUT;
	r=sunxi_musb_wait_irq(musb,urb,tx,rx,remaining,&bus);
	if(r<0)r=-r;
	if(bus_status)*bus_status=bus;
	if(r)return r;
	if(unlikely(usb_urb_cancelled(urb)))return ECANCELED;
	return sunxi_musb_bus_result(musb,bus);
}

uint8_t sunxi_musb_speed_type(usb_speed speed){
	switch(speed){
		case USB_SPEED_LOW:return MUSB_TYPE_SPEED_LOW;
		case USB_SPEED_FULL:return MUSB_TYPE_SPEED_FULL;
		case USB_SPEED_HIGH:return MUSB_TYPE_SPEED_HIGH;
		default:return 0;
	}
}

unsigned sunxi_musb_ep0_packet(const usb_device*udev){
	unsigned packet=udev?udev->descriptor.bMaxPacketSize0:0;
	if(packet==8U||packet==16U||packet==32U||packet==64U)return packet;
	return udev&&udev->speed==USB_SPEED_HIGH?64U:8U;
}

unsigned sunxi_musb_hardware_endpoint(const sunxi_musb*musb,unsigned target){
	return 1U+(target-1U)%(musb->cfg->num_eps-1U);
}

int sunxi_musb_route_device(usb_device*udev,sunxi_musb_route*route){
	usb_device*child,*parent;
	sunxi_musb_device_state*state;
	if(unlikely(!udev||!route||udev->address>USB_MAX_ADDRESS))RET(EINVAL);
	*route=(sunxi_musb_route){.function=udev->address};
	parent=udev->parent;
	if(!parent)return 0;
	if(unlikely(parent->address>USB_MAX_ADDRESS||!udev->port||udev->port>UINT8_MAX))RET(EINVAL);
	state=sunxi_musb_device_state_get(parent,false);
	if(state&&state->hub_ports&&udev->port>state->hub_ports)RET(ERANGE);
	route->hub=parent->address;
	route->port=(uint8_t)udev->port;
	if(udev->speed>USB_SPEED_FULL)return 0;
	child=udev;
	for(;parent;parent=parent->parent){
		if(parent->speed!=USB_SPEED_HIGH){
			child=parent;
			continue;
		}
		if(unlikely(!child->port||child->port>UINT8_MAX||parent->address>USB_MAX_ADDRESS))RET(EINVAL);
		route->hub=parent->address;
		route->port=(uint8_t)child->port;
		state=sunxi_musb_device_state_get(parent,false);
		if(state&&state->multi_tt)route->hub|=MUSB_HUBADDR_MULTI_TT;
		break;
	}
	return 0;
}

void sunxi_musb_program_route(sunxi_musb*musb,unsigned endpoint,bool in,const sunxi_musb_route*route){
	sunxi_musb_select(musb,endpoint);
	if(in){
		sunxi_musb_writeb(musb,SUNXI_MUSB_RXFUNCADDR,route->function);
		sunxi_musb_writeb(musb,SUNXI_MUSB_RXHUBADDR,route->hub);
		sunxi_musb_writeb(musb,SUNXI_MUSB_RXHUBPORT,route->port);
	}else{
		sunxi_musb_writeb(musb,SUNXI_MUSB_TXFUNCADDR,route->function);
		sunxi_musb_writeb(musb,SUNXI_MUSB_TXHUBADDR,route->hub);
		sunxi_musb_writeb(musb,SUNXI_MUSB_TXHUBPORT,route->port);
	}
}

uint8_t sunxi_musb_interval(const usb_urb*urb){
	unsigned interval;
	if(!urb||urb->type==USB_TRANSFER_BULK)return 0;
	interval=urb->interval?:1U;
	if(urb->type==USB_TRANSFER_INTERRUPT&&urb->dev->speed<=USB_SPEED_FULL)
		return (uint8_t)MIN(interval,255U);
	return (uint8_t)MIN(interval,16U);
}

int sunxi_musb_endpoint_parameters(sunxi_musb*musb,usb_urb*urb,unsigned*endpoint,unsigned*packet,unsigned*mult,uint16_t*maxp){
	uint8_t configdata;
	uint16_t raw;
	if(unlikely(!musb||!musb->cfg||!urb||!urb->endpoint||!endpoint||!packet||!mult||!maxp))
		RET(EINVAL);
	*endpoint=urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	raw=usb_get_le16(&urb->endpoint->desc.wMaxPacketSize);
	*packet=raw&0x7ffU;
	*mult=((raw>>11)&3U)+1U;
	if(
		unlikely(
			!*endpoint||!*packet||(raw&0xe000U)||*mult>3U||*packet>SUNXI_MUSB_FIFO_BYTES/(*mult)||
			urb->dev->speed<USB_SPEED_LOW||urb->dev->speed>USB_SPEED_HIGH
		)
	)RET(EMSGSIZE);
	if(urb->dev->speed!=USB_SPEED_HIGH&&*mult!=1U)RET(EPROTO);
	if(urb->type!=USB_TRANSFER_ISOCHRONOUS&&*mult!=1U)RET(ENOTSUP);
	if(*mult!=1U){
		configdata=musb->cfg->no_configdata?SUNXI_MUSB_CONFIGDATA_FALLBACK:
			sunxi_musb_readb(musb,SUNXI_MUSB_CONFIGDATA);
		if(!(configdata&((urb->endpoint_address&USB_DIR_IN)?SUNXI_MUSB_CONFIGDATA_HBRXE:SUNXI_MUSB_CONFIGDATA_HBTXE)))
			RET(ENOTSUP);
	}
	*maxp=(uint16_t)(*packet|((*mult-1U)<<11));
	return 0;
}

int sunxi_musb_program_data_endpoint(
	sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state,
	unsigned hardware,unsigned target,unsigned packet,uint16_t maxp,bool in
){
	sunxi_musb_route route;
	uint16_t toggle_mask=(uint16_t)BIT(target),csr;
	uint8_t type=sunxi_musb_speed_type(urb->dev->speed)|
		(uint8_t)(urb->type<<4)|(uint8_t)target;
	int r;
	if(unlikely(!(type&0xc0U)))return EPROTO;
	if((r=sunxi_musb_route_device(urb->dev,&route))!=0)return r;
	sunxi_musb_program_route(musb,hardware,in,&route);
	sunxi_musb_select(musb,hardware);
	if(in){
		sunxi_musb_ep_writew(musb,MUSB_EP_RXMAXP,maxp);
		sunxi_musb_ep_writeb(musb,MUSB_EP_RXTYPE,type);
		sunxi_musb_ep_writeb(musb,MUSB_EP_RXINTERVAL,sunxi_musb_interval(urb));
		sunxi_musb_flush_endpoint(musb,hardware,false);
		sunxi_musb_select(musb,hardware);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,MUSB_RXCSR_CLRDATATOG);
		if(state->toggle[1]&toggle_mask)
			sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,MUSB_RXCSR_H_WR_DATATOGGLE|MUSB_RXCSR_H_DATATOGGLE);
		else sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,0);
	}else{
		sunxi_musb_ep_writew(musb,MUSB_EP_TXMAXP,maxp);
		sunxi_musb_ep_writeb(musb,MUSB_EP_TXTYPE,type);
		sunxi_musb_ep_writeb(musb,MUSB_EP_TXINTERVAL,sunxi_musb_interval(urb));
		sunxi_musb_flush_endpoint(musb,hardware,true);
		sunxi_musb_select(musb,hardware);
		csr=MUSB_TXCSR_MODE|MUSB_TXCSR_CLRDATATOG;
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
		csr=MUSB_TXCSR_MODE;
		if(state->toggle[0]&toggle_mask)
			csr|=MUSB_TXCSR_H_WR_DATATOGGLE|MUSB_TXCSR_H_DATATOGGLE;
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,csr);
	}
	(void)packet;
	return 0;
}

void sunxi_musb_save_toggle(sunxi_musb*musb,sunxi_musb_device_state*state,unsigned hardware,unsigned target,bool in){
	uint16_t csr,mask=(uint16_t)BIT(target);
	sunxi_musb_select(musb,hardware);
	csr=sunxi_musb_ep_readw(musb,in?MUSB_EP_RXCSR:MUSB_EP_TXCSR);
	if(csr&(in?MUSB_RXCSR_H_DATATOGGLE:MUSB_TXCSR_H_DATATOGGLE))
		state->toggle[in?1:0]|=mask;
	else state->toggle[in?1:0]&=~mask;
}

void sunxi_musb_abort_data(sunxi_musb*musb,unsigned hardware,bool in){
	sunxi_musb_flush_endpoint(musb,hardware,!in);
	sunxi_musb_select(musb,hardware);
	if(in){
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,0);
		sunxi_musb_ep_writeb(musb,MUSB_EP_RXINTERVAL,0);
		sunxi_musb_clear_pending(musb,0,(uint16_t)BIT(hardware),0);
	}else{
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,MUSB_TXCSR_MODE);
		sunxi_musb_ep_writeb(musb,MUSB_EP_TXINTERVAL,0);
		sunxi_musb_clear_pending(musb,(uint16_t)BIT(hardware),0,0);
	}
}

int sunxi_musb_tx_packet(
	sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,
	unsigned hardware,const void*buffer,size_t length,uint16_t*csr_out
){
	uint16_t csr;
	int r;
	sunxi_musb_select(musb,hardware);
	if(length)sunxi_musb_fifo_write(musb,hardware,buffer,length);
	while(true){
		sunxi_musb_clear_pending(musb,(uint16_t)BIT(hardware),0,0);
		sunxi_musb_select(musb,hardware);
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,MUSB_TXCSR_MODE|MUSB_TXCSR_TXPKTRDY);
		r=sunxi_musb_wait(musb,urb,deadline,(uint16_t)BIT(hardware),0,NULL);
		if(r)return r;
		sunxi_musb_select(musb,hardware);
		csr=sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR);
		if(csr&MUSB_TXCSR_H_RXSTALL)return EPIPE;
		if(csr&MUSB_TXCSR_H_ERROR)return ETIMEDOUT;
		if(csr&MUSB_TXCSR_H_NAKTIMEOUT){
			sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,MUSB_TXCSR_MODE);
			if(!sunxi_musb_deadline_remaining(deadline))return ETIMEDOUT;
			continue;
		}
		if(csr&MUSB_TXCSR_TXPKTRDY)return EPROTO;
		if(csr_out)*csr_out=csr;
		return 0;
	}
}

int sunxi_musb_rx_packet(
	sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,
	unsigned hardware,void*buffer,size_t capacity,size_t*actual,bool iso
){
	uint16_t csr,count;
	size_t copy;
	int r;
	if(unlikely(!actual))RET(EINVAL);
	*actual=0;
	while(true){
		sunxi_musb_clear_pending(musb,0,(uint16_t)BIT(hardware),0);
		sunxi_musb_select(musb,hardware);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,MUSB_RXCSR_H_REQPKT);
		r=sunxi_musb_wait(musb,urb,deadline,0,(uint16_t)BIT(hardware),NULL);
		if(r)return r;
		sunxi_musb_select(musb,hardware);
		csr=sunxi_musb_ep_readw(musb,MUSB_EP_RXCSR);
		if(csr&MUSB_RXCSR_H_RXSTALL)return EPIPE;
		if(csr&MUSB_RXCSR_H_ERROR)return ETIMEDOUT;
		if(csr&MUSB_RXCSR_DATAERROR){
			sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,0);
			if(iso)return EILSEQ;
			if(!sunxi_musb_deadline_remaining(deadline))return ETIMEDOUT;
			continue;
		}
		if(iso&&(csr&MUSB_RXCSR_INCOMPRX))return EPROTO;
		if(!(csr&MUSB_RXCSR_RXPKTRDY))return EPROTO;
		count=sunxi_musb_ep_readw(musb,MUSB_EP_RXCOUNT);
		copy=MIN((size_t)count,capacity);
		if(copy)sunxi_musb_fifo_read(musb,hardware,buffer,copy);
		if((size_t)count>copy)
			sunxi_musb_fifo_read(musb,hardware,NULL,(size_t)count-copy);
		*actual=copy;
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,0);
		return (size_t)count>capacity?EOVERFLOW:0;
	}
}

void sunxi_musb_abort_ep0(sunxi_musb*musb){
	sunxi_musb_select(musb,0);
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_FLUSHFIFO);
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_FLUSHFIFO);
	sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
	sunxi_musb_ep_writeb(musb,MUSB_EP_NAKLIMIT0,0);
	sunxi_musb_clear_pending(musb,BIT(0),0,0);
}

static int sunxi_musb_ep0_transaction(sunxi_musb*musb,usb_urb*urb,const sunxi_musb_deadline*deadline,uint16_t command,uint16_t*csr_out){
	uint16_t csr;
	int r;
	while(true){
		sunxi_musb_clear_pending(musb,BIT(0),0,0);
		sunxi_musb_select(musb,0);
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,command);
		r=sunxi_musb_wait(musb,urb,deadline,BIT(0),0,NULL);
		if(r)return r;
		sunxi_musb_select(musb,0);
		csr=sunxi_musb_ep_readw(musb,MUSB_EP_CSR0);
		if(csr&MUSB_CSR0_H_RXSTALL)return EPIPE;
		if(csr&MUSB_CSR0_H_ERROR)return EPROTO;
		if(csr&MUSB_CSR0_H_NAKTIMEOUT){
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
			if(!sunxi_musb_deadline_remaining(deadline))return ETIMEDOUT;
			continue;
		}
		if(csr_out)*csr_out=csr;
		return 0;
	}
}

static int sunxi_musb_program_ep0(sunxi_musb*musb,usb_urb*urb){
	sunxi_musb_route route;
	uint8_t type;
	int r;
	if(unlikely((r=sunxi_musb_route_device(urb->dev,&route))!=0))return r;
	type=sunxi_musb_speed_type(urb->dev->speed);
	if(unlikely(!type))RET(EPROTO);
	sunxi_musb_program_route(musb,0,false,&route);
	sunxi_musb_program_route(musb,0,true,&route);
	sunxi_musb_select(musb,0);
	sunxi_musb_ep_writeb(musb,MUSB_EP_TXTYPE,type);
	sunxi_musb_ep_writeb(musb,MUSB_EP_NAKLIMIT0,SUNXI_MUSB_NAK_LIMIT);
	sunxi_musb_abort_ep0(musb);
	sunxi_musb_select(musb,0);
	sunxi_musb_ep_writeb(musb,MUSB_EP_TXTYPE,type);
	sunxi_musb_ep_writeb(musb,MUSB_EP_NAKLIMIT0,SUNXI_MUSB_NAK_LIMIT);
	return 0;
}

static void sunxi_musb_control_state(usb_urb*urb,sunxi_musb_device_state*state,int result){
	usb_ctrlrequest*setup=&urb->setup_packet;
	uint16_t value,index;
	if(result||(setup->bRequestType&USB_TYPE_MASK)!=USB_TYPE_STANDARD)return;
	value=usb_get_le16(&setup->wValue);
	index=usb_get_le16(&setup->wIndex);
	if(setup->bRequest==USB_REQ_SET_CONFIGURATION||setup->bRequest==USB_REQ_SET_INTERFACE)
		memzero(state->toggle,sizeof(state->toggle));
	else if(
		setup->bRequest==USB_REQ_CLEAR_FEATURE&&
		(setup->bRequestType&USB_RECIP_MASK)==USB_RECIP_ENDPOINT&&value==USB_ENDPOINT_HALT
	){
		unsigned endpoint=index&USB_ENDPOINT_NUMBER_MASK;
		unsigned direction=!!(index&USB_DIR_IN);
		state->toggle[direction]&=~(uint16_t)BIT(endpoint);
	}
}

int sunxi_musb_control_transfer(sunxi_musb*musb,usb_urb*urb,sunxi_musb_device_state*state){
	sunxi_musb_deadline deadline=sunxi_musb_deadline_start(urb);
	bool in=!!(urb->setup_packet.bRequestType&USB_DIR_IN);
	unsigned packet=sunxi_musb_ep0_packet(urb->dev);
	size_t offset=0,count,copy;
	uint16_t csr;
	int r;
	if((r=sunxi_musb_program_ep0(musb,urb))!=0)return r;
	sunxi_musb_select(musb,0);
	sunxi_musb_fifo_write(musb,0,&urb->setup_packet,sizeof(urb->setup_packet));
	if((r=sunxi_musb_ep0_transaction(musb,urb,&deadline,MUSB_CSR0_H_SETUPPKT|MUSB_CSR0_TXPKTRDY,&csr))!=0)goto fail;
	if(urb->transfer_buffer_length&&in){
		while(offset<urb->transfer_buffer_length){
			r=sunxi_musb_ep0_transaction(musb,urb,&deadline,MUSB_CSR0_H_REQPKT,&csr);
			if(r)goto fail;
			if(!(csr&MUSB_CSR0_RXPKTRDY)){
				r=EPROTO;
				goto fail;
			}
			sunxi_musb_select(musb,0);
			count=sunxi_musb_ep_readw(musb,MUSB_EP_COUNT0);
			copy=MIN(count,urb->transfer_buffer_length-offset);
			if(copy)sunxi_musb_fifo_read(musb,0,(uint8_t*)urb->transfer_buffer+offset,copy);
			if(count>copy)sunxi_musb_fifo_read(musb,0,NULL,count-copy);
			offset+=copy;
			urb->actual_length=offset;
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
			if(count>copy){
				r=EOVERFLOW;
				goto fail;
			}
			if(count<packet)break;
		}
	}else if(urb->transfer_buffer_length){
		while(offset<urb->transfer_buffer_length){
			count=MIN((size_t)packet,urb->transfer_buffer_length-offset);
			sunxi_musb_select(musb,0);
			sunxi_musb_fifo_write(musb,0,(const uint8_t*)urb->transfer_buffer+offset,count);
			r=sunxi_musb_ep0_transaction(musb,urb,&deadline,MUSB_CSR0_TXPKTRDY,&csr);
			if(r)goto fail;
			offset+=count;
			urb->actual_length=offset;
		}
	}
	if(in&&urb->transfer_buffer_length)
		r=sunxi_musb_ep0_transaction(musb,urb,&deadline,MUSB_CSR0_H_STATUSPKT|MUSB_CSR0_H_DIS_PING|MUSB_CSR0_TXPKTRDY,&csr);
	else{
		r=sunxi_musb_ep0_transaction(musb,urb,&deadline,MUSB_CSR0_H_STATUSPKT|MUSB_CSR0_H_DIS_PING|MUSB_CSR0_H_REQPKT,&csr);
		if(!r&&csr&MUSB_CSR0_RXPKTRDY){
			sunxi_musb_select(musb,0);
			count=sunxi_musb_ep_readw(musb,MUSB_EP_COUNT0);
			if(count)sunxi_musb_fifo_read(musb,0,NULL,count);
			sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,0);
			if(count)r=EPROTO;
		}
	}
	if(r)goto fail;
	sunxi_musb_control_state(urb,state,0);
	sunxi_musb_abort_ep0(musb);
	return 0;
fail:
	sunxi_musb_abort_ep0(musb);
	return r;
}
