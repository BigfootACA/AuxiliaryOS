/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Allwinner MUSB glue, indexed-register core and dual-role lifecycle.
 */

#define TAG "sunxi-musb"
#include"sunxi-controller.h"
#include<kernel/core/of.h>

const char*const sunxi_musb_phy_names[1]={"usb"};
static spinlock sunxi_musb_sram_lock=spinlock_initiator;
static sunxi_musb*sunxi_musb_sram_owner;

static bool sunxi_musb_range(const sunxi_musb*musb,size_t offset,size_t width){
	return musb&&musb->base&&offset<=musb->length&&
		width<=musb->length-offset;
}

uint8_t sunxi_musb_readb(sunxi_musb*musb,unsigned offset){
	if(sunxi_musb_range(musb,offset,sizeof(uint8_t)))
		return mmio_read8(musb->base+offset);
	return 0;
}

uint16_t sunxi_musb_readw(sunxi_musb*musb,unsigned offset){
	if(sunxi_musb_range(musb,offset,sizeof(uint16_t)))
		return mmio_read16(musb->base+offset);
	return 0;
}

void sunxi_musb_writeb(sunxi_musb*musb,unsigned offset,uint8_t value){
	if(sunxi_musb_range(musb,offset,sizeof(value)))
		mmio_write8(musb->base+offset,value);
}

void sunxi_musb_writew(sunxi_musb*musb,unsigned offset,uint16_t value){
	if(sunxi_musb_range(musb,offset,sizeof(value)))
		mmio_write16(musb->base+offset,value);
}

void sunxi_musb_select(sunxi_musb*musb,unsigned endpoint){
	if(musb&&musb->cfg&&endpoint<musb->cfg->num_eps)
		sunxi_musb_writeb(musb,SUNXI_MUSB_INDEX,(uint8_t)endpoint);
}

static size_t sunxi_musb_ep_offset(unsigned offset){
	/* The public constants already include sunxi's two-byte type-register gap. */
	return SUNXI_MUSB_EPREGS+(size_t)offset;
}

uint8_t sunxi_musb_ep_readb(sunxi_musb*musb,unsigned offset){
	return sunxi_musb_readb(musb,(unsigned)sunxi_musb_ep_offset(offset));
}

uint16_t sunxi_musb_ep_readw(sunxi_musb*musb,unsigned offset){
	return sunxi_musb_readw(musb,(unsigned)sunxi_musb_ep_offset(offset));
}

void sunxi_musb_ep_writeb(sunxi_musb*musb,unsigned offset,uint8_t value){
	sunxi_musb_writeb(musb,(unsigned)sunxi_musb_ep_offset(offset),value);
}

void sunxi_musb_ep_writew(sunxi_musb*musb,unsigned offset,uint16_t value){
	sunxi_musb_writew(musb,(unsigned)sunxi_musb_ep_offset(offset),value);
}

static void*sunxi_musb_fifo_port(sunxi_musb*musb,unsigned endpoint){
	size_t offset;
	if(unlikely(!musb||!musb->cfg||endpoint>=musb->cfg->num_eps))return NULL;
	offset=(size_t)endpoint*sizeof(uint32_t);
	return sunxi_musb_range(musb,offset,sizeof(uint32_t))?
		musb->base+offset:NULL;
}

void sunxi_musb_fifo_read(sunxi_musb*musb,unsigned endpoint,void*buffer,size_t length){
	uint8_t*destination=buffer;
	void*port=sunxi_musb_fifo_port(musb,endpoint);
	while(port&&length>=sizeof(uint32_t)){
		uint32_t value=mmio_read32(port);
		if(destination)memcpy(destination,&value,sizeof(value));
		if(destination)destination+=sizeof(value);
		length-=sizeof(value);
	}
	if(port&&length>=sizeof(uint16_t)){
		uint16_t value=mmio_read16(port);
		if(destination)memcpy(destination,&value,sizeof(value));
		if(destination)destination+=sizeof(value);
		length-=sizeof(value);
	}
	if(port&&length){
		uint8_t value=mmio_read8(port);
		if(destination)*destination=value;
	}
}

void sunxi_musb_fifo_write(sunxi_musb*musb,unsigned endpoint,const void*buffer,size_t length){
	const uint8_t*source=buffer;
	void*port=sunxi_musb_fifo_port(musb,endpoint);
	while(port&&source&&length>=sizeof(uint32_t)){
		uint32_t value;
		memcpy(&value,source,sizeof(value));
		mmio_write32(port,value);
		source+=sizeof(value);
		length-=sizeof(value);
	}
	if(port&&source&&length>=sizeof(uint16_t)){
		uint16_t value;
		memcpy(&value,source,sizeof(value));
		mmio_write16(port,value);
		source+=sizeof(value);
		length-=sizeof(value);
	}
	if(port&&source&&length)mmio_write8(port,*source);
}

void sunxi_musb_flush_endpoint(sunxi_musb*musb,unsigned endpoint,bool direction_in){
	uint16_t value;
	if(unlikely(!musb||!musb->cfg||endpoint>=musb->cfg->num_eps))return;
	sunxi_musb_select(musb,endpoint);
	if(!endpoint){
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_FLUSHFIFO);
		sunxi_musb_ep_writew(musb,MUSB_EP_CSR0,MUSB_CSR0_FLUSHFIFO);
		return;
	}
	if(direction_in){
		value=sunxi_musb_ep_readw(musb,MUSB_EP_TXCSR)&MUSB_TXCSR_MODE;
		value|=MUSB_TXCSR_FLUSHFIFO|MUSB_TXCSR_CLRDATATOG;
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,value);
		sunxi_musb_ep_writew(musb,MUSB_EP_TXCSR,value);
	}else{
		value=MUSB_RXCSR_FLUSHFIFO|MUSB_RXCSR_CLRDATATOG;
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,value);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXCSR,value);
	}
}

void sunxi_musb_ack_hardware(sunxi_musb*musb){
	uint16_t tx=sunxi_musb_readw(musb,SUNXI_MUSB_INTRTX);
	uint16_t rx=sunxi_musb_readw(musb,SUNXI_MUSB_INTRRX);
	uint8_t usb=sunxi_musb_readb(musb,SUNXI_MUSB_INTRUSB);
	if(tx)sunxi_musb_writew(musb,SUNXI_MUSB_INTRTX,tx);
	if(rx)sunxi_musb_writew(musb,SUNXI_MUSB_INTRRX,rx);
	if(usb)sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSB,usb);
}

int sunxi_musb_configure_fifos(sunxi_musb*musb){
	unsigned address=SUNXI_MUSB_EP0_FIFO_BYTES/SUNXI_MUSB_FIFO_ADDRESS_UNIT;
	unsigned units=SUNXI_MUSB_FIFO_BYTES/SUNXI_MUSB_FIFO_ADDRESS_UNIT;
	if(
		unlikely(
			!musb||!musb->cfg||musb->cfg->num_eps<2U||musb->cfg->num_eps>SUNXI_MUSB_MAX_EPS||
			SUNXI_MUSB_EP0_FIFO_BYTES+(musb->cfg->num_eps-1U)*SUNXI_MUSB_FIFO_BYTES*2U>SUNXI_MUSB_FIFO_RAM_BYTES
		)
	)RET(EINVAL);
	for(unsigned endpoint=1;endpoint<musb->cfg->num_eps;endpoint++){
		sunxi_musb_select(musb,endpoint);
		sunxi_musb_writeb(musb,SUNXI_MUSB_TXFIFOSZ,SUNXI_MUSB_FIFO_SIZE_CODE_512);
		sunxi_musb_writew(musb,SUNXI_MUSB_TXFIFOADD,(uint16_t)address);
		address+=units;
		sunxi_musb_writeb(musb,SUNXI_MUSB_RXFIFOSZ,SUNXI_MUSB_FIFO_SIZE_CODE_512);
		sunxi_musb_writew(musb,SUNXI_MUSB_RXFIFOADD,(uint16_t)address);
		address+=units;
		sunxi_musb_ep_writew(musb,MUSB_EP_TXMAXP,SUNXI_MUSB_FIFO_BYTES);
		sunxi_musb_ep_writew(musb,MUSB_EP_RXMAXP,SUNXI_MUSB_FIFO_BYTES);
		sunxi_musb_flush_endpoint(musb,endpoint,true);
		sunxi_musb_flush_endpoint(musb,endpoint,false);
	}
	sunxi_musb_select(musb,0);
	sunxi_musb_ack_hardware(musb);
	sunxi_musb_clear_pending(musb,UINT16_MAX,UINT16_MAX,UINT8_MAX);
	return 0;
}

void sunxi_musb_clear_pending(sunxi_musb*musb,uint16_t tx,uint16_t rx,uint8_t usb){
	uintn_t flags;
	if(!musb)return;
	flags=spinlock_lock_irqsave(&musb->lock);
	musb->pending_tx&=~tx;
	musb->pending_rx&=~rx;
	musb->pending_usb&=~usb;
	spinlock_unlock_irqrestore(&musb->lock,flags);
}

int sunxi_musb_wait_irq(sunxi_musb*musb,usb_urb*urb,uint16_t tx,uint16_t rx,unsigned timeout_ms,uint8_t*bus_status){
	uint64_t deadline=0;
	unsigned spins;
	if(unlikely(!musb||(!tx&&!rx)||!timeout_ms))RET(EINVAL);
	if(bus_status)*bus_status=0;
	if(timer_is_initialized()){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
	}
	spins=timeout_ms>UINT_MAX/100000U?UINT_MAX:timeout_ms*100000U;
	while(true){
		uint16_t matched_tx,matched_rx;
		uint8_t bus;
		uintn_t flags=spinlock_lock_irqsave(&musb->lock);
		matched_tx=musb->pending_tx&tx;
		matched_rx=musb->pending_rx&rx;
		bus=musb->pending_usb;
		if(matched_tx||matched_rx||(bus&SUNXI_MUSB_FATAL_INTERRUPTS)){
			musb->pending_tx&=~matched_tx;
			musb->pending_rx&=~matched_rx;
			musb->pending_usb=0;
			spinlock_unlock_irqrestore(&musb->lock,flags);
			if(bus_status)*bus_status=bus;
			return 0;
		}
		spinlock_unlock_irqrestore(&musb->lock,flags);
		if(usb_urb_cancelled(urb))RET(ECANCELED);
		if(deadline){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!spins--)RET(ETIMEDOUT);
		if(musb->hcd_registered)
			usb_hcd_wait_event(&musb->hcd,1);
		else cpu_relax();
	}
}

static irq_thread_ret sunxi_musb_irq(unsigned irq,void*arg){
	sunxi_musb*musb=arg;
	uint16_t tx,rx,raw_tx,raw_rx,mask;
	uint8_t usb;
	uintn_t flags;
	bool host,gadget;
	(void)irq;
	if(unlikely(!musb||!musb->base||!musb->cfg))return IRQ_THREAD_NONE;
	usb=sunxi_musb_readb(musb,SUNXI_MUSB_INTRUSB);
	raw_tx=sunxi_musb_readw(musb,SUNXI_MUSB_INTRTX);
	raw_rx=sunxi_musb_readw(musb,SUNXI_MUSB_INTRRX);
	mask=(uint16_t)((1U<<musb->cfg->num_eps)-1U);
	tx=raw_tx&mask;
	rx=raw_rx&mask;
	if(!usb&&!raw_tx&&!raw_rx)return IRQ_THREAD_NONE;
	if(usb)sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSB,usb);
	if(raw_tx)sunxi_musb_writew(musb,SUNXI_MUSB_INTRTX,raw_tx);
	if(raw_rx)sunxi_musb_writew(musb,SUNXI_MUSB_INTRRX,raw_rx);
	flags=spinlock_lock_irqsave(&musb->lock);
	host=musb->host_running;
	gadget=musb->gadget_active;
	if(host){
		musb->pending_usb|=usb;
		musb->pending_tx|=tx;
		musb->pending_rx|=rx;
	}
	if(gadget){
		if(musb->pending_gadget_generation!=musb->gadget_generation){
			musb->pending_gadget_usb=0;
			musb->pending_gadget_tx=0;
			musb->pending_gadget_rx=0;
		}
		musb->pending_gadget_generation=musb->gadget_generation;
		musb->pending_gadget_usb|=usb;
		musb->pending_gadget_tx|=tx;
		musb->pending_gadget_rx|=rx;
	}
	spinlock_unlock_irqrestore(&musb->lock,flags);
	if(host){
		sunxi_musb_host_interrupt(musb,usb,tx,rx);
		if(musb->hcd_registered)usb_hcd_notify_event(&musb->hcd,false);
		return IRQ_THREAD_HANDLED;
	}
	return gadget?IRQ_THREAD_WAKE:IRQ_THREAD_HANDLED;
}

static void sunxi_musb_gadget_irq_thread(unsigned irq,void*arg){
	sunxi_musb*musb=arg;
	uint16_t tx,rx;
	uint8_t usb;
	uint64_t generation;
	uintn_t flags;
	(void)irq;
	flags=spinlock_lock_irqsave(&musb->lock);
	usb=musb->pending_gadget_usb;
	tx=musb->pending_gadget_tx;
	rx=musb->pending_gadget_rx;
	generation=musb->pending_gadget_generation;
	musb->pending_gadget_usb=0;
	musb->pending_gadget_tx=0;
	musb->pending_gadget_rx=0;
	spinlock_unlock_irqrestore(&musb->lock,flags);
	if(usb||tx||rx)sunxi_musb_gadget_interrupt(musb,usb,tx,rx,generation);
}

int sunxi_musb_irq_register(sunxi_musb*musb){
	int r;
	if(unlikely(!musb||!musb->dev))RET(EINVAL);
	if((r=of_irq_get(&musb->dev->of,0,&musb->irq,&musb->irq_type))!=0)
		return r;
	if(musb->irq_type!=IRQ_TYPE_NONE&&
	   (r=irq_set_type(musb->irq,musb->irq_type))!=0)return r;
	musb->irq_thread=irq_request_threaded(musb->irq,sunxi_musb_irq,
		sunxi_musb_gadget_irq_thread,musb,musb->dev->id,TASK_PRIORITY_DEFAULT);
	if(!musb->irq_thread)return errno?:ENOMEM;
	musb->irq_registered=true;
	return 0;
}

int sunxi_musb_irq_release(sunxi_musb*musb){
	if(!musb||!musb->irq_registered)return 0;
	irq_free_threaded(musb->irq_thread);
	musb->irq_thread=NULL;
	musb->irq_registered=false;
	return 0;
}

int sunxi_musb_sram_claim(sunxi_musb*musb){
	of_phandle_args args;
	of_node parent,controller;
	fdt tree;
	uint64_t physical,size,map_physical,offset;
	memory_map_flags map_flags={.num=MEM_FLAG_RW};
	uintn_t mapping,flags;
	size_t map_size;
	int node,r;
	if(unlikely(!musb||!musb->dev))RET(EINVAL);
	if(!musb->cfg->has_sram)return 0;
	if((r=of_parse_phandle_with_fixed_args(&musb->dev->of,"allwinner,sram",1,0,&args))!=0)return r;
	if(args.args[0]!=1U||!of_is_enabled(&args.node)||!of_is_compatible(&args.node,"allwinner,sun4i-a10-sram-d"))
		RET(EINVAL);
	if(!(tree=of_node_get_fdt(&args.node)))RET(ENODEV);
	node=of_parent_offset(tree,args.node.node);
	if(node<0)RET(ENODEV);
	parent=(of_node){.fdt=args.node.fdt,.node=node};
	node=of_parent_offset(tree,parent.node);
	if(node<0)RET(ENODEV);
	controller=(of_node){.fdt=args.node.fdt,.node=node};
	if((r=of_address_to_resource(&controller,0,&physical,&size))!=0)return r;
	if(size<SUNXI_MUSB_SRAM_ROUTE_REG+sizeof(uint32_t)||physical>UINTPTR_MAX)RET(ERANGE);
	map_physical=round_down(physical,PAGE_SIZE);
	offset=physical-map_physical;
	if(offset>SIZE_MAX||size>SIZE_MAX-(size_t)offset)RET(EOVERFLOW);
	map_size=round_up((size_t)offset+(size_t)size,PAGE_SIZE);
	if(!map_size||map_physical>UINTPTR_MAX)RET(EOVERFLOW);
	mapping=mm_map_kernel_phy_mem((uintn_t)map_physical,map_size,MEM_MMIO,map_flags);
	if(!mapping)return errno?:ENOMEM;
	flags=spinlock_lock_irqsave(&sunxi_musb_sram_lock);
	if(sunxi_musb_sram_owner){
		spinlock_unlock_irqrestore(&sunxi_musb_sram_lock,flags);
		if((r=mm_unmap_virt(mapping,map_size))!=0){
			musb->sram_mapping=mapping;
			musb->sram_mapping_size=map_size;
			return r;
		}
		RET(EBUSY);
	}
	musb->sram_mapping=mapping;
	musb->sram_mapping_size=map_size;
	musb->sram_control=(uint8_t*)mapping+(size_t)offset+SUNXI_MUSB_SRAM_ROUTE_REG;
	musb->sram_saved=mmio_read32(musb->sram_control);
	mmio_write32(musb->sram_control,musb->sram_saved|SUNXI_MUSB_SRAM_ROUTE_USB);
	musb->sram_claimed=true;
	sunxi_musb_sram_owner=musb;
	spinlock_unlock_irqrestore(&sunxi_musb_sram_lock,flags);
	return 0;
}

int sunxi_musb_sram_release(sunxi_musb*musb){
	uintn_t flags,mapping;
	size_t size;
	int r;
	if(!musb)return 0;
	if(!musb->sram_claimed){
		if(!musb->sram_mapping)return 0;
		if((r=mm_unmap_virt(musb->sram_mapping,musb->sram_mapping_size))!=0)return r;
		musb->sram_mapping=0;
		musb->sram_mapping_size=0;
		musb->sram_control=NULL;
		return 0;
	}
	flags=spinlock_lock_irqsave(&sunxi_musb_sram_lock);
	if(sunxi_musb_sram_owner!=musb){
		spinlock_unlock_irqrestore(&sunxi_musb_sram_lock,flags);
		RET(EINVAL);
	}
	mmio_write32(musb->sram_control,musb->sram_saved);
	mapping=musb->sram_mapping;
	size=musb->sram_mapping_size;
	spinlock_unlock_irqrestore(&sunxi_musb_sram_lock,flags);
	if(mapping&&(r=mm_unmap_virt(mapping,size))!=0)return r;
	flags=spinlock_lock_irqsave(&sunxi_musb_sram_lock);
	if(sunxi_musb_sram_owner==musb)sunxi_musb_sram_owner=NULL;
	musb->sram_claimed=false;
	musb->sram_mapping=0;
	musb->sram_mapping_size=0;
	musb->sram_control=NULL;
	spinlock_unlock_irqrestore(&sunxi_musb_sram_lock,flags);
	return 0;
}

static phy_mode sunxi_musb_phy_mode(usb_role role){
	return role==USB_ROLE_HOST?PHY_MODE_USB_HOST:PHY_MODE_USB_DEVICE;
}

static bool sunxi_musb_role_matches(sunxi_musb*musb,usb_role role){
	switch(role){
		case USB_ROLE_NONE:return !musb->hcd_registered&&!musb->host_running&&
			!musb->gadget_active;
		case USB_ROLE_HOST:return musb->hcd_registered&&musb->host_running&&
			!musb->gadget_active;
		case USB_ROLE_DEVICE:return !musb->hcd_registered&&
			musb->gadget_active;
		default:return false;
	}
}

static int sunxi_musb_quiesce(sunxi_musb*musb){
	int r;
	if((musb->hcd_registered||musb->host_running)&&(r=sunxi_musb_host_deactivate(musb))!=0)return r;
	if(musb->gadget_active&&(r=sunxi_musb_gadget_deactivate(musb,ESHUTDOWN))!=0)return r;
	return 0;
}

static int sunxi_musb_enter_role(sunxi_musb*musb,usb_role role){
	phy_mode mode=sunxi_musb_phy_mode(role);
	int r;
	if(role!=USB_ROLE_HOST&&musb->resources.vbus&&(r=usb_hcd_resources_set_vbus(&musb->resources,false))!=0)return r;
	if((r=usb_hcd_resources_set_mode(&musb->resources,mode))!=0)return r;
	musb->resource_mode=mode;
	switch(role){
		case USB_ROLE_NONE:return 0;
		case USB_ROLE_HOST:
			if(musb->resources.vbus&&(r=usb_hcd_resources_set_vbus(&musb->resources,true))!=0)return r;
			return sunxi_musb_host_activate(musb);
		case USB_ROLE_DEVICE:return sunxi_musb_gadget_activate(musb);
		default:return EINVAL;
	}
}

static int sunxi_musb_restore_role(sunxi_musb*musb,usb_role role){
	int r=sunxi_musb_quiesce(musb);
	if(r)return r;
	return sunxi_musb_enter_role(musb,role);
}

static int sunxi_musb_apply_role_locked(sunxi_musb*musb,usb_role requested){
	usb_role old;
	int original,rollback,r;
	if(unlikely(!musb||requested>USB_ROLE_DEVICE))RET(EINVAL);
	if((requested==USB_ROLE_HOST&&!musb->supports_host)||(requested==USB_ROLE_DEVICE&&!musb->supports_device))RET(ENOTSUP);
	if(musb->removing&&requested!=USB_ROLE_NONE)RET(ENODEV);
	if(requested==musb->current_role&&!musb->role_dirty&&sunxi_musb_role_matches(musb,requested))return 0;
	old=musb->current_role;
	if((r=sunxi_musb_quiesce(musb))!=0){
		musb->role_dirty=true;
		return r;
	}
	if((r=sunxi_musb_enter_role(musb,requested))==0){
		musb->current_role=requested;
		musb->role_dirty=false;
		dev_info(musb->dev,"MUSB role changed to %s",usb_role_string(requested));
		return 0;
	}
	original=r;
	rollback=sunxi_musb_restore_role(musb,old);
	if(rollback){
		musb->current_role=USB_ROLE_NONE;
		musb->role_dirty=true;
		dev_err(
			musb->dev,"MUSB role %s failed (%s), rollback to %s failed: %s",
			usb_role_string(requested),strerror(original),usb_role_string(old),strerror(rollback)
		);
		return rollback;
	}
	musb->current_role=old;
	musb->role_dirty=false;
	return original;
}

int sunxi_musb_apply_role(sunxi_musb*musb,usb_role role){
	int r;
	if(unlikely(!musb))RET(EINVAL);
	if((r=mutex_lock(&musb->role_lock))!=0)return r;
	r=sunxi_musb_apply_role_locked(musb,role);
	mutex_unlock(&musb->role_lock);
	return r;
}
