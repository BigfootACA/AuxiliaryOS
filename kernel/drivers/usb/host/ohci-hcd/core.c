/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Polling OHCI host controller core and synchronous transfers
 */

#define TAG "ohci-hcd"
#include"ohci-hcd.h"

#define OHCI_PORT_RESET_MSEC    50U
#define OHCI_PORT_RESET_HW_MSEC 10U

static uint32_t ohci_swap32(bool swap,uint32_t value){
	return swap?__builtin_bswap32(value):value;
}

static uint16_t ohci_swap16(bool swap,uint16_t value){
	return swap?__builtin_bswap16(value):value;
}

uint32_t ohci_readl(ohci_controller*ohci,unsigned offset){
	uint32_t mask=0,value;
	if(ohci->amd756){
		if(offset==OHCI_REG_RH_DESCRIPTOR_A)mask=0xfc0fe000U;
		else if(offset>=OHCI_REG_RH_PORT(1)&&offset<=OHCI_REG_RH_PORT(OHCI_MAX_ROOT_PORTS))mask=0xffe0fce0U;
	}
	for(unsigned retry=0;;retry++){
		value=ohci_swap32(ohci->big_endian_mmio,mmio_read32(ohci->base+offset));
		if(!(value&mask)||retry>=100U)return value;
		cpu_relax();
	}
}

void ohci_writel(ohci_controller*ohci,unsigned offset,uint32_t value){
	mmio_write32(ohci->base+offset,ohci_swap32(ohci->big_endian_mmio,value));
}

uint32_t ohci_cpu_to_hc(ohci_controller*ohci,uint32_t value){
	return ohci_swap32(ohci->big_endian_desc,value);
}

uint32_t ohci_hc_to_cpu(ohci_controller*ohci,uint32_t value){
	return ohci_swap32(ohci->big_endian_desc,value);
}

uint16_t ohci_cpu_to_hc16(ohci_controller*ohci,uint16_t value){
	return ohci_swap16(ohci->big_endian_desc,value);
}

uint16_t ohci_hc16_to_cpu(ohci_controller*ohci,uint16_t value){
	return ohci_swap16(ohci->big_endian_desc,value);
}

uint16_t*ohci_psw(ohci_controller*ohci,ohci_td*td,unsigned index){
	return &td->psw[ohci->big_endian_desc?(index^1U):index];
}

bool ohci_irq_handler(unsigned irq,void*arg){
	ohci_controller*ohci=arg;
	uint32_t enabled,pending,status;
	(void)irq;
	if(unlikely(!ohci||!ohci->base))return false;
	status=ohci_readl(ohci,OHCI_REG_INTERRUPT_STATUS);
	enabled=ohci_readl(ohci,OHCI_REG_INTERRUPT_ENABLE);
	if(status==UINT32_MAX||enabled==UINT32_MAX)return false;
	pending=status&enabled&OHCI_INTERRUPT_EVENTS;
	if(!pending)return false;
	if(pending&OHCI_INTERRUPT_FATAL)ohci->running=false;
	ohci_writel(ohci,OHCI_REG_INTERRUPT_STATUS,pending);
	usb_hcd_notify_event(&ohci->hcd,!!(pending&OHCI_INTERRUPT_ROOT_HUB));
	return true;
}

int ohci_wait(ohci_controller*ohci,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_ms){
	for(unsigned elapsed=0;elapsed<=timeout_ms;elapsed++){
		uint32_t value=ohci_readl(ohci,offset);
		if(value==UINT32_MAX)RET(ENODEV);
		if((value&mask)==expected)return 0;
		if(elapsed==timeout_ms)break;
		usb_hcd_delay_ms(1);
	}
	RET(ETIMEDOUT);
}

bool ohci_dma32(dma_addr_t dma,size_t size){
	return dma<=UINT32_MAX&&(!size||size-1<=UINT32_MAX-dma);
}

void ohci_hcca_clear(ohci_controller*ohci){
	memzero(ohci->hcca,sizeof(*ohci->hcca));
	dma_sync_single_for_device(ohci->dev,ohci->hcca_dma,sizeof(*ohci->hcca),DMA_BIDIRECTIONAL);
}

uint16_t ohci_frame_number(ohci_controller*ohci){
	uint32_t value;
	dma_sync_single_for_cpu(ohci->dev,ohci->hcca_dma,sizeof(*ohci->hcca),DMA_BIDIRECTIONAL);
	value=ohci_hc_to_cpu(ohci,ohci->hcca->frame_number);
	if(ohci->big_endian_desc&&!ohci->no_big_frame_no)value>>=16;
	return (uint16_t)value;
}

void ohci_periodic_clear(ohci_controller*ohci){
	dma_sync_single_for_cpu(ohci->dev,ohci->hcca_dma,sizeof(*ohci->hcca),DMA_BIDIRECTIONAL);
	memzero(ohci->hcca->interrupt_table,sizeof(ohci->hcca->interrupt_table));
	dma_sync_single_for_device(ohci->dev,ohci->hcca_dma,sizeof(ohci->hcca->interrupt_table),DMA_TO_DEVICE);
}

static void ohci_power_ports(ohci_controller*ohci,uint32_t descriptor){
	if(ohci->amd756)return;
	if(descriptor&OHCI_RH_NO_POWER_SWITCHING)return;
	if(descriptor&OHCI_RH_POWER_SWITCH_MODE){
		for(unsigned port=1;port<=ohci->max_ports;port++)
			ohci_writel(ohci,OHCI_REG_RH_PORT(port),OHCI_PORT_POWER);
	}else ohci_writel(ohci,OHCI_REG_RH_STATUS,OHCI_RH_SET_GLOBAL_POWER);
}

int ohci_start(usb_hcd*hcd){
	ohci_controller*ohci=hcd?hcd->data:NULL;
	uint32_t control,descriptor,interval,delay;
	int r;
	if(unlikely(!ohci||!ohci->base))RET(EINVAL);
	control=ohci_readl(ohci,OHCI_REG_CONTROL);
	if(control==UINT32_MAX)RET(ENODEV);
	if(control&OHCI_CONTROL_IR){
		ohci_writel(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_OWNERSHIP);
		if((r=ohci_wait(ohci,OHCI_REG_CONTROL,OHCI_CONTROL_IR,0,500))!=0)
			return r;
	}
	ohci_writel(ohci,OHCI_REG_INTERRUPT_DISABLE,UINT32_MAX);
	ohci_writel(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_RESET);
	if((r=ohci_wait(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_RESET,0,100))!=0)
		return r;
	ohci->dma_quiesced=true;
	ohci_hcca_clear(ohci);
	interval=OHCI_FRAME_INTERVAL|
		((((6U*(OHCI_FRAME_INTERVAL-210U))/7U)&0x7fffU)<<16);
	ohci_writel(ohci,OHCI_REG_HCCA,(uint32_t)ohci->hcca_dma);
	ohci_writel(ohci,OHCI_REG_CONTROL_HEAD,0);
	ohci_writel(ohci,OHCI_REG_BULK_HEAD,0);
	ohci_writel(ohci,OHCI_REG_FRAME_INTERVAL,interval);
	ohci_writel(ohci,OHCI_REG_PERIODIC_START,(9U*OHCI_FRAME_INTERVAL)/10U);
	ohci_writel(ohci,OHCI_REG_LOW_SPEED_THRESHOLD,OHCI_LOW_SPEED_THRESHOLD);
	ohci_writel(ohci,OHCI_REG_INTERRUPT_STATUS,UINT32_MAX);
	control=ohci_readl(ohci,OHCI_REG_CONTROL);
	if(control==UINT32_MAX)RET(ENODEV);
	control&=~(OHCI_CONTROL_STATE_MASK|OHCI_CONTROL_PERIODIC_ENABLE|
		OHCI_CONTROL_ISO_ENABLE|OHCI_CONTROL_CONTROL_ENABLE|
		OHCI_CONTROL_BULK_ENABLE);
	if(ohci->remote_wakeup_connected)control|=OHCI_CONTROL_RWC;
	control=(control&~3U)|3U|OHCI_CONTROL_OPERATIONAL;
	ohci->dma_quiesced=false;
	ohci_writel(ohci,OHCI_REG_CONTROL,control);
	descriptor=ohci_readl(ohci,OHCI_REG_RH_DESCRIPTOR_A);
	if(descriptor==UINT32_MAX)RET(ENODEV);
	ohci_power_ports(ohci,descriptor);
	delay=((descriptor>>24)&0xffU)*2U;
	usb_hcd_delay_ms(MAX(delay,20U));
	ohci->running=true;
	return 0;
}

void ohci_enable_interrupts(ohci_controller*ohci){
	if(unlikely(!ohci||!ohci->base))return;
	ohci_writel(ohci,OHCI_REG_INTERRUPT_STATUS,UINT32_MAX);
	ohci_writel(ohci,OHCI_REG_INTERRUPT_ENABLE,OHCI_INTERRUPT_EVENTS|OHCI_INTERRUPT_MASTER);
}

void ohci_stop(usb_hcd*hcd){
	ohci_controller*ohci=hcd?hcd->data:NULL;
	uint32_t control;
	int r;
	if(!ohci)return;
	ohci_writel(ohci,OHCI_REG_INTERRUPT_DISABLE,UINT32_MAX);
	control=ohci_readl(ohci,OHCI_REG_CONTROL);
	if(control==UINT32_MAX){
		ohci->dma_quiesced=false;
		ohci->running=false;
		return;
	}
	control&=~(OHCI_CONTROL_STATE_MASK|OHCI_CONTROL_PERIODIC_ENABLE|
		OHCI_CONTROL_ISO_ENABLE|OHCI_CONTROL_CONTROL_ENABLE|
		OHCI_CONTROL_BULK_ENABLE);
	ohci_writel(ohci,OHCI_REG_CONTROL,control|OHCI_CONTROL_RESET);
	r=ohci_wait(ohci,OHCI_REG_CONTROL,OHCI_CONTROL_STATE_MASK,OHCI_CONTROL_RESET,10);
	if(!r){
		ohci_writel(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_RESET);
		r=ohci_wait(ohci,OHCI_REG_COMMAND,OHCI_COMMAND_RESET,0,100);
	}
	ohci->dma_quiesced=r==0;
	ohci->running=false;
}

ohci_device_state*ohci_device_state_get(usb_device*udev,bool allocate){
	ohci_device_state*state;
	if(!udev)return NULL;
	if((state=udev->hcd_data)||!allocate)return state;
	if(!(state=zalloc(sizeof(*state))))return NULL;
	udev->hcd_data=state;
	return state;
}

int ohci_reset_root_port(ohci_controller*ohci,unsigned port,usb_speed*speed){
	uint32_t value;
	int r;
	if(unlikely(!port||port>ohci->max_ports))RET(EINVAL);
	for(unsigned elapsed=0;elapsed<OHCI_PORT_RESET_MSEC;elapsed+=OHCI_PORT_RESET_HW_MSEC){
		value=ohci_readl(ohci,OHCI_REG_RH_PORT(port));
		if(value==UINT32_MAX)RET(ENODEV);
		if(!(value&OHCI_PORT_CONNECT))RET(ENODEV);
		if(value&OHCI_PORT_RESET_CHANGE)
			ohci_writel(ohci,OHCI_REG_RH_PORT(port),OHCI_PORT_RESET_CHANGE);
		ohci_writel(ohci,OHCI_REG_RH_PORT(port),OHCI_PORT_RESET);
		usb_hcd_delay_ms(OHCI_PORT_RESET_HW_MSEC);
		if((r=ohci_wait(ohci,OHCI_REG_RH_PORT(port),OHCI_PORT_RESET,0,OHCI_PORT_RESET_HW_MSEC))!=0)return r;
	}
	usb_hcd_delay_ms(OHCI_PORT_RESET_HW_MSEC);
	value=ohci_readl(ohci,OHCI_REG_RH_PORT(port));
	if(value==UINT32_MAX)RET(ENODEV);
	if((value&(OHCI_PORT_CONNECT|OHCI_PORT_ENABLE))!=(OHCI_PORT_CONNECT|OHCI_PORT_ENABLE))RET(ENODEV);
	if(speed)*speed=value&OHCI_PORT_LOW_SPEED?USB_SPEED_LOW:USB_SPEED_FULL;
	ohci_writel(ohci,OHCI_REG_RH_PORT(port),value&OHCI_PORT_CHANGE_MASK);
	return 0;
}

int ohci_reset_device(usb_hcd*hcd,usb_device*udev){
	ohci_controller*ohci=hcd?hcd->data:NULL;
	ohci_device_state*state;
	if(unlikely(!ohci||!udev))RET(EINVAL);
	if(!udev->parent)CHKRET(ohci_reset_root_port(ohci,udev->port,NULL));
	if(unlikely(!(state=ohci_device_state_get(udev,true))))RET(ENOMEM);
	memzero(state,sizeof(*state));
	return 0;
}

void ohci_free_device(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data);
	udev->hcd_data=NULL;
}

int ohci_bounce_map(ohci_controller*ohci,usb_urb*urb,bool in,ohci_bounce*bounce){
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	bounce->cpu=dma_alloc_coherent(ohci->dev,bounce->length,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(!ohci_dma32(bounce->dma,bounce->length)){
		dma_free_coherent(ohci->dev,bounce->length,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	if(!in)memcpy(bounce->cpu,urb->transfer_buffer,bounce->length);
	dma_sync_single_for_device(ohci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void ohci_bounce_unmap(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,bool in,bool copy){
	if(!bounce->cpu)return;
	if(in&&copy&&urb->actual_length){
		dma_sync_single_for_cpu(ohci->dev,bounce->dma,bounce->length,bounce->direction);
		memcpy(urb->transfer_buffer,bounce->cpu,MIN(urb->actual_length,bounce->length));
	}
	dma_free_coherent(ohci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

void ohci_bounce_unmap_iso(ohci_controller*ohci,usb_urb*urb,ohci_bounce*bounce,bool in){
	if(!bounce->cpu)return;
	if(in){
		dma_sync_single_for_cpu(ohci->dev,bounce->dma,bounce->length,bounce->direction);
		for(unsigned i=0;i<urb->number_of_packets;i++){
			usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[i];
			size_t count=packet->actual_length;
			if(count>packet->length||packet->offset>bounce->length||count>bounce->length-packet->offset)continue;
			if(count)memcpy((uint8_t*)urb->transfer_buffer+packet->offset,(uint8_t*)bounce->cpu+packet->offset,count);
		}
	}
	dma_free_coherent(ohci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

size_t ohci_td_chunk(dma_addr_t dma,size_t remaining,unsigned max_packet){
	size_t limit=2U*PAGE_SIZE-(size_t)(dma&(PAGE_SIZE-1U));
	size_t count=MIN(remaining,limit);
	if(count<remaining&&max_packet)count-=count%max_packet;
	return count;
}

unsigned ohci_data_td_count(dma_addr_t dma,size_t length,unsigned max_packet){
	unsigned count=0;
	while(length){
		size_t chunk=ohci_td_chunk(dma,length,max_packet);
		if(!chunk||count==UINT_MAX)return 0;
		count++;
		dma+=chunk;
		length-=chunk;
	}
	return count;
}

dma_addr_t ohci_td_dma(ohci_transfer*transfer,unsigned index){
	return transfer->dma+(dma_addr_t)((uint8_t*)&transfer->tds[index]-(uint8_t*)transfer->block);
}

void ohci_fill_td(ohci_controller*ohci,ohci_td*td,dma_addr_t buffer,size_t length,uint32_t info,dma_addr_t next){
	memzero(td,sizeof(*td));
	td->info=ohci_cpu_to_hc(ohci,OHCI_TD_CC_NOT_ACCESSED|info);
	td->cbp=ohci_cpu_to_hc(ohci,length?(uint32_t)buffer:0);
	td->next=ohci_cpu_to_hc(ohci,(uint32_t)next);
	td->be=ohci_cpu_to_hc(ohci,length?(uint32_t)(buffer+length-1U):0);
}

void ohci_fill_itd(ohci_controller*ohci,ohci_td*td,dma_addr_t buffer,size_t length,uint16_t frame,dma_addr_t next,bool interrupt){
	uint32_t info=OHCI_TD_CC_NOT_ACCESSED|frame;
	memzero(td,sizeof(*td));
	if(!interrupt)info|=OHCI_TD_DELAY_INTERRUPT(6);
	td->info=ohci_cpu_to_hc(ohci,info);
	td->cbp=ohci_cpu_to_hc(ohci,length?(uint32_t)buffer&~0xfffU:0);
	td->next=ohci_cpu_to_hc(ohci,(uint32_t)next);
	td->be=ohci_cpu_to_hc(ohci,length?(uint32_t)(buffer+length-1U):0);
	*ohci_psw(ohci,td,0)=ohci_cpu_to_hc16(ohci,(uint16_t)(OHCI_ITD_PSW_NOT_ACCESSED|(length?((uint32_t)buffer&0xfffU):0)));
}

unsigned ohci_ep0_packet(usb_device*udev){
	unsigned packet=udev->descriptor.bMaxPacketSize0;
	if(packet==8||packet==16||packet==32||packet==64)return packet;
	return 8;
}

int ohci_fill_ed(ohci_controller*ohci,ohci_transfer*transfer,usb_urb*urb,unsigned max_packet,ohci_device_state*state){
	uint8_t endpoint=urb->type==USB_TRANSFER_CONTROL?0:
		urb->endpoint_address&USB_ENDPOINT_NUMBER_MASK;
	unsigned direction=!!(urb->endpoint_address&USB_DIR_IN);
	uint32_t info=(uint32_t)urb->dev->address|((uint32_t)endpoint<<7)|
		((uint32_t)max_packet<<16),head=(uint32_t)ohci_td_dma(transfer,0);
	if(urb->dev->speed==USB_SPEED_LOW)info|=OHCI_ED_LOW_SPEED;
	else if(urb->dev->speed!=USB_SPEED_FULL)RET(ENOTSUP);
	if(transfer->isochronous)info|=OHCI_ED_ISO;
	if(urb->type!=USB_TRANSFER_CONTROL)
		info|=direction?OHCI_ED_DIRECTION_IN:OHCI_ED_DIRECTION_OUT;
	if(!transfer->isochronous&&urb->type!=USB_TRANSFER_CONTROL&&(state->toggle[direction]&BIT(endpoint)))head|=OHCI_ED_CARRY;
	transfer->ed->info=ohci_cpu_to_hc(ohci,info);
	transfer->ed->head=ohci_cpu_to_hc(ohci,head);
	transfer->ed->tail=ohci_cpu_to_hc(ohci,(uint32_t)ohci_td_dma(transfer,transfer->td_count));
	transfer->ed->next=0;
	return 0;
}

int ohci_prepare_iso_schedule(ohci_controller*ohci,usb_urb*urb,ohci_transfer*transfer){
	unsigned exponent=urb->endpoint->desc.bInterval,interval,lead,delta;
	uint64_t span;
	uint16_t current,start;
	if(!exponent||exponent>16U)RET(EINVAL);
	interval=1U<<(exponent-1U);
	current=ohci_frame_number(ohci);
	if(urb->transfer_flags&USB_ISO_ASAP){
		lead=MAX(8U,MIN(interval,32U));
		start=(uint16_t)(current+lead);
	}else{
		start=(uint16_t)urb->start_frame;
	}
	delta=(uint16_t)(start-current);
	if(!(urb->transfer_flags&USB_ISO_ASAP)&&(delta<2U||delta>=0x8000U))RET(EXDEV);
	span=(uint64_t)(urb->number_of_packets-1U)*interval;
	if(span>=0x8000U||delta>=0x8000U-span)RET(EFBIG);
	urb->interval=interval;
	urb->start_frame=start;
	transfer->periodic_step=MIN(interval,OHCI_PERIODIC_SLOTS);
	transfer->periodic_phase=start&(transfer->periodic_step-1U);
	return 0;
}
