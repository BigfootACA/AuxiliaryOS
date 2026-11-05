/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Polling EHCI host controller core and synchronous transfers
 */

#define TAG "ehci-hcd"
#include"ehci-hcd.h"

static uint32_t ehci_swap32(bool swap,uint32_t value){
	return swap?__builtin_bswap32(value):value;
}

uint32_t ehci_readl(ehci_controller*ehci,unsigned offset){
	uint32_t value=ehci->io.read32?
		ehci->io.read32(ehci->io.context,ehci->op+offset):mmio_read32(ehci->op+offset);
	return ehci_swap32(ehci->big_endian_mmio,value);
}

void ehci_writel(ehci_controller*ehci,unsigned offset,uint32_t value){
	value=ehci_swap32(ehci->big_endian_mmio,value);
	if(ehci->io.write32)ehci->io.write32(ehci->io.context,ehci->op+offset,value);
	else mmio_write32(ehci->op+offset,value);
}

uint32_t ehci_cap_readl(ehci_controller*ehci,unsigned offset){
	uint32_t value=ehci->io.read32?
		ehci->io.read32(ehci->io.context,ehci->base+offset):mmio_read32(ehci->base+offset);
	return ehci_swap32(ehci->big_endian_mmio,value);
}

uint32_t ehci_cpu_to_hc(ehci_controller*ehci,uint32_t value){
	return ehci_swap32(ehci->big_endian_desc,value);
}

uint32_t ehci_hc_to_cpu(ehci_controller*ehci,uint32_t value){
	return ehci_swap32(ehci->big_endian_desc,value);
}

bool ehci_irq_handler(unsigned irq,void*arg){
	ehci_controller*ehci=arg;
	uint32_t interrupt,pending,status;
	(void)irq;
	if(unlikely(!ehci||!ehci->op))return false;
	status=ehci_readl(ehci,EHCI_OP_STATUS);
	interrupt=ehci_readl(ehci,EHCI_OP_INTERRUPT);
	if(status==UINT32_MAX||interrupt==UINT32_MAX)return false;
	pending=status&interrupt&EHCI_STS_IRQ_MASK;
	if(!pending)return false;
	if(pending&EHCI_STS_FATAL)ehci->running=false;
	ehci_writel(ehci,EHCI_OP_STATUS,pending);
	usb_hcd_notify_event(&ehci->hcd,!!(pending&EHCI_STS_PORT_CHANGE));
	return true;
}

int ehci_wait(ehci_controller*ehci,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_ms){
	for(unsigned elapsed=0;elapsed<=timeout_ms;elapsed++){
		uint32_t value=ehci_readl(ehci,offset);
		if(value==UINT32_MAX)RET(ENODEV);
		if((value&mask)==expected)return 0;
		if(elapsed==timeout_ms)break;
		usb_hcd_delay_ms(1);
	}
	RET(ETIMEDOUT);
}

bool ehci_dma32(ehci_controller*ehci,dma_addr_t dma,size_t size){
	if(size&&dma>UINT64_MAX-(uint64_t)(size-1U))return false;
	if(ehci->hcc_params&BIT(0))return true;
	return dma<=UINT32_MAX&&(!size||size-1<=UINT32_MAX-dma);
}

bool ehci_schedule_dma(ehci_controller*ehci,dma_addr_t dma,size_t size){
	if(ehci->force_31bit_dma&&(dma>0x7fffffffU||(size&&size-1U>0x7fffffffU-dma)))return false;
	return ehci_dma32(ehci,dma,size)&&(uint32_t)(dma>>32)==ehci->segment;
}

uint32_t ehci_qh_link(dma_addr_t dma){
	return ((uint32_t)dma&~0x1fU)|EHCI_LINK_QH;
}

uint32_t ehci_periodic_end(ehci_controller*ehci){
	if(ehci->use_dummy_qh)
		return ehci_qh_link(ehci->dummy_dma);
	return EHCI_LINK_END;
}

unsigned ehci_frame_index(ehci_controller*ehci){
	unsigned value=ehci_readl(ehci,EHCI_OP_FRAME_INDEX);
	if(ehci->frame_index_bug&&!(value&7U))
		value=ehci_readl(ehci,EHCI_OP_FRAME_INDEX);
	return value;
}

void ehci_init_schedules(ehci_controller*ehci){
	memzero(ehci->async_head,sizeof(*ehci->async_head));
	ehci->async_head->next=ehci_cpu_to_hc(ehci,ehci_qh_link(ehci->async_dma));
	ehci->async_head->info1=ehci_cpu_to_hc(ehci,EHCI_QH_HEAD);
	ehci->async_head->qtd_next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	ehci->async_head->alternate=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	if(ehci->use_dummy_qh){
		memzero(ehci->dummy,sizeof(*ehci->dummy));
		ehci->dummy->next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
		ehci->dummy->qtd_next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
		ehci->dummy->alternate=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	}
	for(unsigned i=0;i<EHCI_PERIODIC_FRAMES;i++)
		ehci->periodic[i]=ehci_cpu_to_hc(ehci,ehci_periodic_end(ehci));
	dma_sync_single_for_device(ehci->dev,ehci->async_dma,PAGE_SIZE,DMA_TO_DEVICE);
	dma_sync_single_for_device(ehci->dev,ehci->periodic_dma,PAGE_SIZE,DMA_TO_DEVICE);
}

static int ehci_halt(ehci_controller*ehci){
	uint32_t command=ehci_readl(ehci,EHCI_OP_COMMAND);
	uint32_t status=ehci_readl(ehci,EHCI_OP_STATUS);
	if(command==UINT32_MAX||status==UINT32_MAX)RET(ENODEV);
	if(status&EHCI_STS_HALTED)return 0;
	ehci_writel(ehci,EHCI_OP_COMMAND,command&~EHCI_CMD_RUN);
	return ehci_wait(ehci,EHCI_OP_STATUS,EHCI_STS_HALTED,EHCI_STS_HALTED,100);
}

int ehci_start(usb_hcd*hcd){
	ehci_controller*ehci=hcd?hcd->data:NULL;
	uint32_t command;
	int r;
	if(unlikely(!ehci||!ehci->op))RET(EINVAL);
	if((r=ehci_halt(ehci))!=0)return r;
	ehci_writel(ehci,EHCI_OP_COMMAND,EHCI_CMD_RESET);
	if((r=ehci_wait(ehci,EHCI_OP_COMMAND,EHCI_CMD_RESET,0,100))!=0)return r;
	if(ehci->reset_done&&(r=ehci->reset_done(ehci)))return r;
	if(ehci->quark&&ehci->op+0x88U<=ehci->base+ehci->length)
		ehci_writel(ehci,0x84U,0x007f007fU);
	ehci_init_schedules(ehci);
	ehci_writel(ehci,EHCI_OP_INTERRUPT,0);
	ehci_writel(ehci,EHCI_OP_STATUS,0x3fU);
	ehci_writel(ehci,EHCI_OP_SEGMENT,ehci->segment);
	ehci_writel(ehci,EHCI_OP_PERIODIC,(uint32_t)ehci->periodic_dma);
	ehci_writel(ehci,EHCI_OP_ASYNC,(uint32_t)ehci->async_dma);
	command=ehci_readl(ehci,EHCI_OP_COMMAND);
	if(command==UINT32_MAX)RET(ENODEV);
	command&=~(EHCI_CMD_RESET|EHCI_CMD_PERIODIC_ENABLE|
		EHCI_CMD_ASYNC_ENABLE);
	ehci_writel(ehci,EHCI_OP_COMMAND,command|EHCI_CMD_RUN);
	ehci->dma_quiesced=false;
	ehci_writel(ehci,EHCI_OP_CONFIGURED,EHCI_CONFIGURED_FLAG);
	usb_hcd_delay_ms(5);
	if(ehci->is_aspeed)
		r=ehci_wait(ehci,EHCI_OP_COMMAND,EHCI_CMD_RUN,EHCI_CMD_RUN,100);
	else r=ehci_wait(ehci,EHCI_OP_STATUS,EHCI_STS_HALTED,0,100);
	if(r){
		ehci_writel(ehci,EHCI_OP_INTERRUPT,0);
		if(ehci_halt(ehci)==0)ehci->dma_quiesced=true;
		return r;
	}
	if(ehci->hcs_params&BIT(4))for(unsigned port=1;port<=ehci->max_ports;port++){
		uint32_t value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
		if(value==UINT32_MAX)RET(ENODEV);
		value&=~EHCI_PORT_CHANGE_MASK;
		ehci_writel(ehci,EHCI_OP_PORTSC(port),value|EHCI_PORT_POWER);
	}
	usb_hcd_delay_ms(20);
	ehci->running=true;
	return 0;
}

void ehci_enable_interrupts(ehci_controller*ehci){
	if(unlikely(!ehci||!ehci->op))return;
	ehci_writel(ehci,EHCI_OP_STATUS,0x3fU);
	ehci_writel(ehci,EHCI_OP_INTERRUPT,EHCI_STS_IRQ_MASK);
}

void ehci_stop(usb_hcd*hcd){
	ehci_controller*ehci=hcd?hcd->data:NULL;
	if(!ehci||!ehci->op)return;
	ehci_writel(ehci,EHCI_OP_INTERRUPT,0);
	ehci->dma_quiesced=ehci_halt(ehci)==0;
	if(ehci->dma_quiesced){
		ehci_writel(ehci,EHCI_OP_CONFIGURED,0);
		(void)ehci_readl(ehci,EHCI_OP_CONFIGURED);
	}
	ehci->running=false;
}

ehci_device_state*ehci_device_state_get(usb_device*udev,bool allocate){
	ehci_device_state*state;
	if(!udev)return NULL;
	if((state=udev->hcd_data)||!allocate)return state;
	if(!(state=zalloc(sizeof(*state))))return NULL;
	udev->hcd_data=state;
	return state;
}

int ehci_reset_root_port(ehci_controller*ehci,unsigned port){
	uint32_t value;
	if(unlikely(!port||port>ehci->max_ports))RET(EINVAL);
	value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
	if(value==UINT32_MAX)RET(ENODEV);
	if(!(value&EHCI_PORT_CONNECT))RET(ENODEV);
	value=EHCI_PORT_NEUTRAL(value);
	ehci_writel(ehci,EHCI_OP_PORTSC(port),value|EHCI_PORT_POWER|EHCI_PORT_RESET);
	usb_hcd_delay_ms(50);
	value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
	if(value==UINT32_MAX)RET(ENODEV);
	value=EHCI_PORT_NEUTRAL(value)&~EHCI_PORT_RESET;
	ehci_writel(ehci,EHCI_OP_PORTSC(port),value);
	usb_hcd_delay_ms(10);
	value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
	if(value==UINT32_MAX)RET(ENODEV);
	if(!(value&EHCI_PORT_CONNECT))RET(ENODEV);
	if(!(value&EHCI_PORT_ENABLE)){
		if(!ehci->has_tt)
			ehci_writel(ehci,EHCI_OP_PORTSC(port),EHCI_PORT_NEUTRAL(value)|EHCI_PORT_OWNER);
		RET(ENODEV);
	}
	ehci_writel(ehci,EHCI_OP_PORTSC(port),EHCI_PORT_NEUTRAL(value)|(value&EHCI_PORT_CHANGE_MASK));
	return 0;
}

int ehci_reset_device(usb_hcd*hcd,usb_device*udev){
	ehci_controller*ehci=hcd?hcd->data:NULL;
	ehci_device_state*state;
	if(unlikely(!ehci||!udev))RET(EINVAL);
	if(!udev->parent)CHKRET(ehci_reset_root_port(ehci,udev->port));
	if(unlikely(!(state=ehci_device_state_get(udev,true))))RET(ENOMEM);
	memzero(state,sizeof(*state));
	return 0;
}

void ehci_free_device(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data);
	udev->hcd_data=NULL;
}

int ehci_bounce_map(ehci_controller*ehci,usb_urb*urb,bool in,ehci_bounce*bounce){
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	bounce->cpu=dma_alloc_coherent(ehci->dev,bounce->length,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(!ehci_dma32(ehci,bounce->dma,bounce->length)){
		dma_free_coherent(ehci->dev,bounce->length,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	if(!in)memcpy(bounce->cpu,urb->transfer_buffer,bounce->length);
	dma_sync_single_for_device(ehci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void ehci_bounce_unmap(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,bool in,bool copy){
	if(!bounce->cpu)return;
	if(in&&copy&&urb->actual_length){
		dma_sync_single_for_cpu(ehci->dev,bounce->dma,bounce->length,bounce->direction);
		memcpy(urb->transfer_buffer,bounce->cpu,MIN(urb->actual_length,bounce->length));
	}
	dma_free_coherent(ehci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

int ehci_iso_bounce_map(ehci_controller*ehci,usb_urb*urb,bool in,ehci_bounce*bounce){
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	bounce->cpu=dma_alloc_coherent(ehci->dev,bounce->length,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(!ehci_dma32(ehci,bounce->dma,bounce->length)){
		dma_free_coherent(ehci->dev,bounce->length,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	memzero(bounce->cpu,bounce->length);
	if(!in)for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		if(packet->length)
			memcpy((uint8_t*)bounce->cpu+packet->offset,(uint8_t*)urb->transfer_buffer+packet->offset,packet->length);
	}
	dma_sync_single_for_device(ehci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void ehci_iso_bounce_unmap(ehci_controller*ehci,usb_urb*urb,ehci_bounce*bounce,bool in){
	if(!bounce->cpu)return;
	dma_sync_single_for_cpu(ehci->dev,bounce->dma,bounce->length,bounce->direction);
	if(in)for(unsigned i=0;i<urb->number_of_packets;i++){
		usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
		size_t count=MIN(packet->actual_length,packet->length);
		if(count)memcpy((uint8_t*)urb->transfer_buffer+packet->offset,(uint8_t*)bounce->cpu+packet->offset,count);
	}
	dma_free_coherent(ehci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

size_t ehci_qtd_chunk(dma_addr_t address,size_t remaining,unsigned max_packet){
	size_t limit=5U*PAGE_SIZE-(size_t)(address&(PAGE_SIZE-1U));
	size_t count=MIN(remaining,MIN(limit,(size_t)0x7fffU));
	if(count<remaining&&max_packet)count-=count%max_packet;
	return count;
}

unsigned ehci_data_qtd_count(dma_addr_t dma,size_t length,unsigned max_packet){
	unsigned count=0;
	while(length){
		size_t chunk=ehci_qtd_chunk(dma,length,max_packet);
		if(!chunk||count==UINT_MAX)return 0;
		count++;
		dma+=chunk;
		length-=chunk;
	}
	return count;
}

dma_addr_t ehci_qtd_dma(ehci_transfer*transfer,unsigned index){
	return transfer->dma+(dma_addr_t)((uint8_t*)&transfer->qtds[index]-(uint8_t*)transfer->block);
}

void ehci_fill_qtd(ehci_controller*ehci,ehci_qtd*qtd,dma_addr_t buffer,size_t length,uint32_t token){
	dma_addr_t page;
	memzero(qtd,sizeof(*qtd));
	qtd->next=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	qtd->alternate=ehci_cpu_to_hc(ehci,EHCI_LINK_END);
	qtd->token=ehci_cpu_to_hc(ehci,token|((uint32_t)length<<16));
	if(!length)return;
	qtd->buffer[0]=ehci_cpu_to_hc(ehci,(uint32_t)buffer);
	qtd->buffer_hi[0]=ehci_cpu_to_hc(ehci,(uint32_t)(buffer>>32));
	page=(buffer+PAGE_SIZE)&~((dma_addr_t)PAGE_SIZE-1U);
	for(unsigned i=1;i<5;i++,page+=PAGE_SIZE){
		qtd->buffer[i]=ehci_cpu_to_hc(ehci,(uint32_t)page);
		qtd->buffer_hi[i]=ehci_cpu_to_hc(ehci,(uint32_t)(page>>32));
	}
}

unsigned ehci_ep0_packet(usb_device*udev){
	unsigned packet=udev->descriptor.bMaxPacketSize0;
	if(packet==8||packet==16||packet==32||packet==64)return packet;
	return udev->speed==USB_SPEED_HIGH?64:8;
}

int ehci_tt_info(ehci_controller*ehci,usb_device*udev,uint8_t*hub,uint8_t*port){
	usb_device*child=udev;
	usb_device*parent;
	if(unlikely(!ehci||!udev||!hub||!port))RET(EINVAL);
	while((parent=child->parent)){
		if(parent->speed==USB_SPEED_HIGH){
			if(!parent->address||child->port>127)RET(EINVAL);
			*hub=parent->address;
			*port=(uint8_t)child->port;
			return 0;
		}
		child=parent;
	}
	if(ehci->has_tt&&child->port<=127U){
		*hub=0;
		*port=(uint8_t)child->port;
		return 0;
	}
	RET(ENODEV);
}
