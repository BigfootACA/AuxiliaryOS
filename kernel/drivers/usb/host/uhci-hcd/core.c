/* SPDX-License-Identifier: GPL-2.0 */
/* Linux UHCI lifecycle, register and root-port behavior adapted to this HCD core. */

#define TAG "uhci-hcd"
#include"uhci-hcd.h"

#define UHCI_PORT_RESET_MSEC 50U
#define UHCI_PORT_SETTLE_MSEC 10U

static uint16_t uhci_cpu_to_le16(uint16_t value){
	#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
	#else
	return __builtin_bswap16(value);
	#endif
}

static uint32_t uhci_cpu_to_le32(uint32_t value){
	#if __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__
	return value;
	#else
	return __builtin_bswap32(value);
	#endif
}

static uint16_t uhci_le16_to_cpu(uint16_t value){
	return uhci_cpu_to_le16(value);
}

static uint32_t uhci_le32_to_cpu(uint32_t value){
	return uhci_cpu_to_le32(value);
}

uint8_t uhci_readb(uhci_controller*uhci,unsigned offset){
	return mmio_read8(uhci->base+offset);
}

uint16_t uhci_readw(uhci_controller*uhci,unsigned offset){
	return uhci_le16_to_cpu(mmio_read16(uhci->base+offset));
}

uint32_t uhci_readl(uhci_controller*uhci,unsigned offset){
	return uhci_le32_to_cpu(mmio_read32(uhci->base+offset));
}

void uhci_writeb(uhci_controller*uhci,unsigned offset,uint8_t value){
	mmio_write8(uhci->base+offset,value);
}

void uhci_writew(uhci_controller*uhci,unsigned offset,uint16_t value){
	mmio_write16(uhci->base+offset,uhci_cpu_to_le16(value));
}

void uhci_writel(uhci_controller*uhci,unsigned offset,uint32_t value){
	mmio_write32(uhci->base+offset,uhci_cpu_to_le32(value));
}

bool uhci_irq_handler(unsigned irq,void*arg){
	uhci_controller*uhci=arg;
	uint16_t status;
	(void)irq;
	if(unlikely(!uhci||!uhci->base))return false;
	status=uhci_readw(uhci,UHCI_REG_STATUS);
	if(status==UINT16_MAX||!(status&UHCI_STATUS_EVENTS))return false;
	uhci_writew(uhci,UHCI_REG_STATUS,status&UHCI_STATUS_EVENTS);
	if(status&(UHCI_STATUS_SYSTEM|UHCI_STATUS_PROCESS))uhci->running=false;
	usb_hcd_notify_event(&uhci->hcd,!!(status&UHCI_STATUS_RESUME));
	return true;
}

int uhci_wait16(uhci_controller*uhci,unsigned offset,uint16_t mask,uint16_t expected,unsigned timeout_ms){
	for(unsigned elapsed=0;elapsed<=timeout_ms;elapsed++){
		uint16_t value=uhci_readw(uhci,offset);
		if(value==UINT16_MAX)RET(ENODEV);
		if((value&mask)==expected)return 0;
		if(elapsed==timeout_ms)break;
		usb_hcd_delay_ms(1);
	}
	RET(ETIMEDOUT);
}

bool uhci_dma32(dma_addr_t dma,size_t size){
	return dma<=UINT32_MAX&&(!size||size-1U<=UINT32_MAX-dma);
}

unsigned uhci_frame_number(uhci_controller*uhci){
	return uhci_readw(uhci,UHCI_REG_FRAME_NUMBER)&(UHCI_NUM_FRAMES-1U);
}

void uhci_frame_list_clear(uhci_controller*uhci){
	if(!uhci||!uhci->frame_list)return;
	for(unsigned frame=0;frame<UHCI_NUM_FRAMES;frame++)
		uhci->frame_list[frame]=uhci_cpu_to_le32(UHCI_LINK_TERMINATE);
	dma_sync_single_for_device(uhci->dev,uhci->frame_dma,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list),DMA_BIDIRECTIONAL);
}

static uint16_t uhci_port_neutral(uint16_t value){
	return value&~(UHCI_PORT_CHANGE_MASK|UHCI_PORT_WRITE_ZERO);
}

static void uhci_port_clear_changes(uhci_controller*uhci,unsigned port,uint16_t value){
	uint16_t changes=value&UHCI_PORT_CHANGE_MASK;
	if(changes)uhci_writew(uhci,UHCI_REG_PORT(port),uhci_port_neutral(value)|changes);
}

static int uhci_reset_controller(uhci_controller*uhci){
	uhci_writew(uhci,UHCI_REG_INTERRUPT,0);
	uhci_writew(uhci,UHCI_REG_COMMAND,0);
	uhci_writew(uhci,UHCI_REG_COMMAND,UHCI_COMMAND_RESET);
	usb_hcd_delay_ms(1);
	CHKRET(uhci_wait16(uhci,UHCI_REG_COMMAND,UHCI_COMMAND_RESET,0,100));
	uhci_writew(uhci,UHCI_REG_STATUS,UHCI_STATUS_EVENTS);
	return 0;
}

int uhci_start(usb_hcd*hcd){
	uhci_controller*uhci=hcd?hcd->data:NULL;
	int r;
	if(unlikely(!uhci||!uhci->base||!uhci->frame_list))RET(EINVAL);
	if(uhci->pdev){
		uint16_t legacy;
		if(pci_read_config_word(uhci->pdev,UHCI_PCI_LEGACY,&legacy)==0)
			(void)pci_write_config_word(uhci->pdev,UHCI_PCI_LEGACY,UHCI_PCI_LEGACY_DEFAULT);
	}
	if((r=uhci_reset_controller(uhci))!=0)return r;
	uhci->dma_quiesced=true;
	uhci_frame_list_clear(uhci);
	uhci_writel(uhci,UHCI_REG_FRAME_BASE,(uint32_t)uhci->frame_dma);
	uhci_writew(uhci,UHCI_REG_FRAME_NUMBER,0);
	uhci_writeb(uhci,UHCI_REG_SOF,64);
	mem_barrier();
	uhci_writew(uhci,UHCI_REG_INTERRUPT,UHCI_INTERRUPT_ALL);
	uhci->dma_quiesced=false;
	uhci_writew(uhci,UHCI_REG_COMMAND,UHCI_COMMAND_RUN|UHCI_COMMAND_CONFIGURED|UHCI_COMMAND_MAX_PACKET);
	if((r=uhci_wait16(uhci,UHCI_REG_STATUS,UHCI_STATUS_HALTED,0,100))!=0){
		uhci_stop(hcd);
		return r;
	}
	uhci->running=true;
	return 0;
}

void uhci_enable_interrupts(uhci_controller*uhci){
	if(unlikely(!uhci||!uhci->base))return;
	uhci_writew(uhci,UHCI_REG_STATUS,UHCI_STATUS_EVENTS);
	uhci_writew(uhci,UHCI_REG_INTERRUPT,UHCI_INTERRUPT_ALL);
}

void uhci_stop(usb_hcd*hcd){
	uhci_controller*uhci=hcd?hcd->data:NULL;
	int r;
	if(!uhci)return;
	uhci_writew(uhci,UHCI_REG_INTERRUPT,0);
	uhci_writew(uhci,UHCI_REG_COMMAND,0);
	r=uhci_wait16(uhci,UHCI_REG_STATUS,UHCI_STATUS_HALTED,UHCI_STATUS_HALTED,100);
	if(!r)r=uhci_reset_controller(uhci);
	uhci->dma_quiesced=r==0;
	uhci->running=false;
}

uhci_device_state*uhci_device_state_get(usb_device*udev,bool allocate){
	uhci_device_state*state;
	if(!udev)return NULL;
	if((state=udev->hcd_data)||!allocate)return state;
	if(!(state=zalloc(sizeof(*state))))return NULL;
	udev->hcd_data=state;
	return state;
}

int uhci_reset_root_port(uhci_controller*uhci,unsigned port,usb_speed*speed){
	uint16_t value;
	if(unlikely(!uhci||!port||port>uhci->max_ports))RET(EINVAL);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	if(value==UINT16_MAX||!(value&UHCI_PORT_CONNECT))RET(ENODEV);
	uhci_port_clear_changes(uhci,port,value);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	uhci_writew(uhci,UHCI_REG_PORT(port),uhci_port_neutral(value)|UHCI_PORT_RESET);
	usb_hcd_delay_ms(UHCI_PORT_RESET_MSEC);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	uhci_writew(uhci,UHCI_REG_PORT(port),uhci_port_neutral(value)&~UHCI_PORT_RESET);
	usb_hcd_delay_ms(uhci->wait_for_hp?1U:UHCI_PORT_SETTLE_MSEC);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	if(value==UINT16_MAX||!(value&UHCI_PORT_CONNECT))RET(ENODEV);
	uhci_port_clear_changes(uhci,port,value);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	uhci_writew(uhci,UHCI_REG_PORT(port),uhci_port_neutral(value)|UHCI_PORT_ENABLE);
	usb_hcd_delay_ms(UHCI_PORT_SETTLE_MSEC);
	value=uhci_readw(uhci,UHCI_REG_PORT(port));
	if((value&(UHCI_PORT_CONNECT|UHCI_PORT_ENABLE))!=(UHCI_PORT_CONNECT|UHCI_PORT_ENABLE))RET(ENODEV);
	uhci_port_clear_changes(uhci,port,value);
	if(speed)*speed=value&UHCI_PORT_LOW_SPEED?USB_SPEED_LOW:USB_SPEED_FULL;
	return 0;
}

int uhci_reset_device(usb_hcd*hcd,usb_device*udev){
	uhci_controller*uhci=hcd?hcd->data:NULL;
	uhci_device_state*state;
	if(unlikely(!uhci||!udev))RET(EINVAL);
	if(!udev->parent)CHKRET(uhci_reset_root_port(uhci,udev->port,NULL));
	if(unlikely(!(state=uhci_device_state_get(udev,true))))RET(ENOMEM);
	memzero(state,sizeof(*state));
	return 0;
}

void uhci_free_device(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data);
	udev->hcd_data=NULL;
}

int uhci_bounce_map(uhci_controller*uhci,usb_urb*urb,bool in,uhci_bounce*bounce){
	memzero(bounce,sizeof(*bounce));
	if(!urb->transfer_buffer_length)return 0;
	bounce->length=urb->transfer_buffer_length;
	bounce->direction=in?DMA_FROM_DEVICE:DMA_TO_DEVICE;
	bounce->cpu=dma_alloc_coherent(uhci->dev,bounce->length,&bounce->dma);
	if(!bounce->cpu)RET(ENOMEM);
	if(!uhci_dma32(bounce->dma,bounce->length)){
		dma_free_coherent(uhci->dev,bounce->length,bounce->cpu,bounce->dma);
		memzero(bounce,sizeof(*bounce));
		RET(EOVERFLOW);
	}
	if(!in)memcpy(bounce->cpu,urb->transfer_buffer,bounce->length);
	dma_sync_single_for_device(uhci->dev,bounce->dma,bounce->length,bounce->direction);
	return 0;
}

void uhci_bounce_unmap(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,bool in,bool copy){
	if(!bounce->cpu)return;
	if(in&&copy&&urb->actual_length){
		dma_sync_single_for_cpu(uhci->dev,bounce->dma,bounce->length,bounce->direction);
		memcpy(urb->transfer_buffer,bounce->cpu,MIN(urb->actual_length,bounce->length));
	}
	dma_free_coherent(uhci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}

void uhci_bounce_unmap_iso(uhci_controller*uhci,usb_urb*urb,uhci_bounce*bounce,bool in){
	if(!bounce->cpu)return;
	if(in){
		dma_sync_single_for_cpu(uhci->dev,bounce->dma,bounce->length,bounce->direction);
		for(unsigned index=0;index<urb->number_of_packets;index++){
			usb_iso_packet_descriptor*packet=&urb->iso_frame_desc[index];
			size_t count=MIN(packet->actual_length,packet->length);
			if(count)memcpy((uint8_t*)urb->transfer_buffer+packet->offset,(uint8_t*)bounce->cpu+packet->offset,count);
		}
	}
	dma_free_coherent(uhci->dev,bounce->length,bounce->cpu,bounce->dma);
	memzero(bounce,sizeof(*bounce));
}
