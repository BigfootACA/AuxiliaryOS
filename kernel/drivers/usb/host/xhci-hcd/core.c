/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Polling xHCI host-controller core based on the xHCI 1.x programming model
 */

#define TAG "xhci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../xhci.h"

#define XHCI_LEGACY_BIOS_OWNED  BIT(16)
#define XHCI_LEGACY_OS_OWNED    BIT(24)
#define XHCI_LEGACY_DISABLE_SMI ((7U<<1)|(0xffU<<5)|(7U<<17))
#define XHCI_LEGACY_SMI_EVENTS  (7U<<29)
#define PCI_VENDOR_ID_ASMEDIA   0x1b21
#define PCI_VENDOR_ID_AMD       0x1022
#define PCI_VENDOR_ID_ATI       0x1002
#define PCI_VENDOR_ID_RENESAS   0x1912
#define PCI_VENDOR_ID_TI        0x104c
#define PCI_VENDOR_ID_VIA       0x1106
#define PCI_VENDOR_ID_ZHAOXIN   0x1d17

static bool xhci_force_32bit_dma(const pci_dev*pdev){
	if(!pdev||pdev->vendor!=PCI_VENDOR_ID_ASMEDIA)return false;
	switch(pdev->device){
		case 0x1142:
		case 0x1242:
		case 0x2142:
		case 0x3242:return true;
		default:return false;
	}
}

static bool xhci_trb_overfetch(const pci_dev*pdev){
	if(!pdev)return false;
	if(pdev->vendor==PCI_VENDOR_ID_VIA&&pdev->device==0x3483)return true;
	return pdev->vendor==PCI_VENDOR_ID_ZHAOXIN&&(pdev->device==0x9202||pdev->device==0x9203);
}

static uint8_t xhci_endpoint_interval_limit(const pci_dev*pdev){
	if(!pdev)return 15;
	if(pdev->vendor==PCI_VENDOR_ID_TI&&pdev->device==0x8241)return 6;
	if(
		(pdev->vendor==PCI_VENDOR_ID_AMD&&
		(pdev->device==0x13ed||pdev->device==0x13ee||pdev->device==0x148c||pdev->device==0x15d4||
		pdev->device==0x15d5||pdev->device==0x15e0||pdev->device==0x15e1||pdev->device==0x15e5))||
		(pdev->vendor==PCI_VENDOR_ID_ATI&&pdev->device==0x7316)
	)return 8;
	return 15;
}

static void write64(void*reg,uint64_t value){
	mmio_write32(reg,(uint32_t)value);
	mmio_write32((uint8_t*)reg+4,(uint32_t)(value>>32));
}

static bool xhci_irq_handler(unsigned irq,void*arg){
	xhci_controller*xhci=arg;
	uint32_t status;
	uint32_t iman;
	uint32_t pending;
	(void)irq;
	if(unlikely(!xhci||!xhci->op||!xhci->runtime))return false;
	__atomic_add_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
	status=mmio_read32(xhci->op+4);
	iman=mmio_read32(xhci->runtime+0x20);
	pending=status&XHCI_STS_IRQ_MASK;
	if(!(pending||(iman&XHCI_IMAN_PENDING))){
		bool handled=xhci->pdev&&xhci->pdev->irq_mode!=PCI_IRQ_LEGACY;
		__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
		return handled;
	}
	if(pending)mmio_write32(xhci->op+4,pending);
	if(iman&XHCI_IMAN_PENDING)mmio_write32(xhci->runtime+0x20,(iman&XHCI_IMAN_ENABLE)|XHCI_IMAN_PENDING);
	if(!__atomic_load_n(&xhci->hcd.handoff_closed,__ATOMIC_SEQ_CST))
		usb_hcd_notify_event(&xhci->hcd,!!(pending&XHCI_STS_PORT_CHANGE));
	__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
	return true;
}

static int xhci_legacy_handoff(xhci_controller*xhci){
	unsigned offset=((xhci->hcc_params>>16)&0xffffU)*4U;
	unsigned seen=0;
	while(offset&&seen++<64U){
		uint32_t header;
		unsigned next;
		unsigned id;
		if(offset>xhci->length-4)RET(EPROTO);
		header=mmio_read32(xhci->base+offset);
		id=header&0xffU;
		next=((header>>8)&0xffU)*4U;
		if(id==1){
			if(
				xhci->pdev&&
				((xhci->pdev->vendor==PCI_VENDOR_ID_TI&&xhci->pdev->device==0x8241)||
				(xhci->pdev->vendor==PCI_VENDOR_ID_RENESAS&&xhci->pdev->device==0x0014))
			){
				header=(header|XHCI_LEGACY_OS_OWNED)&
					~XHCI_LEGACY_BIOS_OWNED;
				mmio_write32(xhci->base+offset,header);
			}
			mmio_write8(xhci->base+offset+3,1);
			for(unsigned tries=0;mmio_read8(xhci->base+offset+2)&&tries<100;tries++)
				usb_hcd_delay_ms(10);
			if(mmio_read8(xhci->base+offset+2)){
				header=mmio_read32(xhci->base+offset);
				mmio_write32(xhci->base+offset,(header|XHCI_LEGACY_OS_OWNED)&~XHCI_LEGACY_BIOS_OWNED);
			}
			if(offset<=xhci->length-8){
				uint32_t control=mmio_read32(xhci->base+offset+4);
				control&=XHCI_LEGACY_DISABLE_SMI;
				mmio_write32(xhci->base+offset+4,control|XHCI_LEGACY_SMI_EVENTS);
			}
		}
		if(!next){
			offset=0;
			break;
		}
		if(next<4||offset>xhci->length-next)RET(EPROTO);
		offset+=next;
	}
	if(offset)RET(ELOOP);
	return 0;
}

static int xhci_halt_reset(xhci_controller*xhci){
	uint32_t command;
	CHKRET(usb_hcd_wait32(xhci->op+4,XHCI_STS_CNR,0,5000));
	command=mmio_read32(xhci->op);
	mmio_write32(xhci->op,command&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE));
	CHKRET(usb_hcd_wait32(xhci->op+4,XHCI_STS_HALTED,XHCI_STS_HALTED,1000));
	mmio_write32(xhci->op,(command&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE))|XHCI_CMD_RESET);
	CHKRET(usb_hcd_wait32(xhci->op,XHCI_CMD_RESET,0,1000));
	CHKRET(usb_hcd_wait32(xhci->op+4,XHCI_STS_CNR,0,1000));
	return 0;
}

static int xhci_program(xhci_controller*xhci){
	uint32_t page_sizes=mmio_read32(xhci->op+8);
	unsigned page_bit=PAGE_SIZE_BITS-12;
	if(page_bit>=16||!(page_sizes&BIT(page_bit)))RET(ENOTSUP);
	write64(xhci->op+0x18,xhci->command_ring.dma|1U);
	write64(xhci->op+0x30,xhci->dcbaa_dma);
	mmio_write32(xhci->op+0x38,(mmio_read32(xhci->op+0x38)&~0xffU)|xhci->max_slots);
	mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING);
	mmio_write32(xhci->runtime+0x28,1);
	write64(xhci->runtime+0x30,xhci->erst_dma);
	write64(xhci->runtime+0x38,xhci->event_ring.dma|BIT(3));
	mem_barrier();
	xhci->dma_quiesced=false;
	mmio_write32(xhci->op,mmio_read32(xhci->op)|XHCI_CMD_RUN);
	CHKRET(usb_hcd_wait32(xhci->op+4,XHCI_STS_HALTED,0,1000));
	if(mmio_read32(xhci->op+4)&XHCI_STS_FATAL)RET(EIO);
	xhci->running=true;
	for(unsigned port=1;port<=xhci->max_ports;port++){
		uint8_t*reg=xhci->op+0x400+(port-1U)*0x10;
		uint32_t value=XHCI_PORT_NEUTRAL(mmio_read32(reg));
		mmio_write32(reg,value|XHCI_PORT_POWER);
	}
	usb_hcd_delay_ms(20);
	return 0;
}

static void xhci_enable_interrupts(xhci_controller*xhci){
	if(unlikely(!xhci||!xhci->op||!xhci->runtime))return;
	mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING|XHCI_IMAN_ENABLE);
	mmio_write32(xhci->op,mmio_read32(xhci->op)|XHCI_CMD_INTERRUPT_ENABLE);
}

static int xhci_start(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	uint32_t hcs2;
	int r;
	if(unlikely(!xhci||!xhci->base))RET(EINVAL);
	if((r=xhci_legacy_handoff(xhci))!=0)return r;
	if((r=xhci_halt_reset(xhci))!=0)return r;
	xhci->dma_quiesced=true;
	hcs2=mmio_read32(xhci->base+8);
	xhci->scratchpad_count=((hcs2>>27)&0x1fU)|((hcs2>>16)&0x3e0U);
	if((r=xhci_alloc_controller_memory(xhci))!=0)return r;
	if((r=xhci_program(xhci))!=0){
		int halt_r;
		mmio_write32(xhci->op,mmio_read32(xhci->op)&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE));
		halt_r=usb_hcd_wait32(xhci->op+4,XHCI_STS_HALTED,XHCI_STS_HALTED,1000);
		xhci->running=false;
		xhci->dma_quiesced=halt_r==0;
		if(!halt_r)xhci_free_controller_memory(xhci);
		return r;
	}
	return 0;
}

static void xhci_stop(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	int r=0;
	if(!xhci)return;
	if(xhci->op){
		mmio_write32(xhci->op,mmio_read32(xhci->op)&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_ENABLE));
		if(xhci->runtime)mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING);
		r=usb_hcd_wait32(xhci->op+4,XHCI_STS_HALTED,XHCI_STS_HALTED,1000);
		mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	}
	xhci->running=false;
	xhci->dma_quiesced=r==0;
	if(xhci->dma_quiesced)xhci_free_controller_memory(xhci);
}

int xhci_reset_root_port(xhci_controller*xhci,unsigned port,usb_speed*speed){
	uint8_t*reg;
	uint32_t value;
	unsigned id;
	if(unlikely(!port||port>xhci->max_ports))RET(EINVAL);
	reg=xhci->op+0x400+(port-1U)*0x10;
	value=mmio_read32(reg);
	if(!(value&XHCI_PORT_CCS))RET(ENODEV);
	value=XHCI_PORT_NEUTRAL(value);
	mmio_write32(reg,value|XHCI_PORT_POWER|XHCI_PORT_RESET);
	CHKRET(usb_hcd_wait32(reg,XHCI_PORT_RESET,0,500));
	usb_hcd_delay_ms(10);
	value=mmio_read32(reg);
	if((value&(XHCI_PORT_CCS|XHCI_PORT_PED))!=(XHCI_PORT_CCS|XHCI_PORT_PED))RET(ENODEV);
	id=XHCI_PORT_SPEED(value);
	if(speed&&(*speed=xhci_speed_from_id(xhci,port,id))==USB_SPEED_UNKNOWN)
		RET(EPROTO);
	mmio_write32(reg,XHCI_PORT_NEUTRAL(value)|XHCI_PORT_CHANGE_MASK);
	return 0;
}

static int xhci_reset_device(usb_hcd*hcd,usb_device*udev){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev;
	unsigned locked=0;
	int r;
	if(unlikely(!xhci||!udev))RET(EINVAL);
	if(!udev->parent&&(r=xhci_reset_root_port(xhci,udev->port,NULL))!=0)return r;
	if(!(xdev=udev->hcd_data)){
		CHKRET(xhci_alloc_device(xhci,udev));
		xdev=udev->hcd_data;
		return xhci_address_device(xhci,xdev,true);
	}
	if(!udev->registered)return xhci_address_device(xhci,xdev,true);
	for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
		if((r=mutex_lock_uninterruptible(&xdev->endpoints[i].transfer_lock))!=0)goto unlock;
		locked++;
	}
	r=xhci_command(xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_RESET_DEVICE)|((uint32_t)xdev->slot_id<<24),NULL);
	if(!r)for(unsigned i=2;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
		xhci_endpoint*ep=&xdev->endpoints[i];
		xhci_clear_endpoint_state(xhci,ep);
	}
	unlock:
	while(locked)mutex_unlock(&xdev->endpoints[locked--].transfer_lock);
	return r;
}

static void xhci_release_device(usb_hcd*hcd,usb_device*udev){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	if(xhci)xhci_free_usb_device(xhci,udev);
}

static int xhci_hub_configure(
	usb_hcd*hcd,usb_device*udev,unsigned ports,
	unsigned tt_think_time,bool multi_tt
){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev=udev?udev->hcd_data:NULL;
	if(unlikely(!xhci||!xdev))RET(ENODEV);
	return xhci_configure_hub(xhci,xdev,ports,tt_think_time,multi_tt);
}

static int xhci_hcd_scan_ports(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	return xhci_scan_ports(xhci);
}

static const usb_hcd_ops xhci_ops={
	.start=xhci_start,
	.stop=xhci_stop,
	.submit_urb=xhci_submit_urb,
	.reset_device=xhci_reset_device,
	.configure_hub=xhci_hub_configure,
	.scan_ports=xhci_hcd_scan_ports,
	.alloc_streams=xhci_alloc_streams,
	.free_streams=xhci_free_streams,
	.free_device=xhci_release_device,
	.parallel_urbs=true,
};

int xhci_controller_init(
	xhci_controller*xhci,device*dev,pci_dev*pdev,
	void*base,size_t length,const char*name
){
	uint32_t hcs1;
	uint32_t capreg;
	uint32_t dboff;
	uint32_t rtsoff;
	uint32_t irq_flags;
	size_t doorbell_bytes;
	unsigned caplength;
	int r;
	if(unlikely(!xhci))RET(EINVAL);
	memzero(xhci,sizeof(*xhci));
	xhci->dma_quiesced=true;
	if(unlikely(!dev||!base||length<0x420||!name||!name[0]))RET(EINVAL);
	xhci->dev=dev;
	xhci->pdev=pdev;
	xhci->base=base;
	xhci->length=length;
	dev_verbose(dev,"xHCI init: base=%p length=0x%zx",base,length);
	capreg=mmio_read32(base);
	caplength=capreg&0xffU;
	xhci->version=(uint16_t)(capreg>>16);
	dev_verbose(dev,"xHCI init: caplength=0x%x version=0x%x",caplength,xhci->version);
	if(caplength<0x20||caplength>length-0x400||xhci->version<0x90){
		log_debug("%s: invalid xHCI capability header at %p length=0x%zx: caplength=0x%x version=0x%x",dev->id,base,length,caplength,xhci->version);
		RET(ENODEV);
	}
	hcs1=mmio_read32((uint8_t*)base+4);
	xhci->hcc_params=mmio_read32((uint8_t*)base+0x10);
	dev_verbose(dev,"xHCI init: hcs1=0x%x hcc=0x%x",hcs1,xhci->hcc_params);
	xhci->force_32bit_dma=xhci_force_32bit_dma(pdev);
	xhci->max_slots=hcs1&0xffU;
	xhci->max_ports=(hcs1>>24)&0xffU;
	xhci->context_size=(xhci->hcc_params&BIT(2))?64:32;
	xhci->page_size=PAGE_SIZE;
	xhci->max_endpoint_interval=xhci_endpoint_interval_limit(pdev);
	xhci->trb_overfetch=xhci_trb_overfetch(pdev);
	dboff=mmio_read32((uint8_t*)base+0x14)&~3U;
	rtsoff=mmio_read32((uint8_t*)base+0x18)&~0x1fU;
	doorbell_bytes=(xhci->max_slots+1U)*4U;
	if(
		!xhci->max_slots||!xhci->max_ports||doorbell_bytes>length||dboff>length-doorbell_bytes||rtsoff>length-0x40||
		caplength+0x400U+xhci->max_ports*0x10U>length
	)RET(ERANGE);
	xhci->op=(uint8_t*)base+caplength;
	xhci->runtime=(uint8_t*)base+rtsoff;
	xhci->doorbells=(uint8_t*)base+dboff;
	xhci->port_protocols=zalloc(sizeof(*xhci->port_protocols)*xhci->max_ports);
	if(!xhci->port_protocols)RET(ENOMEM);
	mutex_init(&xhci->command_lock,name);
	mutex_init(&xhci->event_lock,name);
	if((r=xhci_parse_protocols(xhci))!=0){
		free(xhci->port_protocols);
		xhci->port_protocols=NULL;
		return r;
	}
	dev_verbose(dev,"xHCI init: protocols parsed");
	xhci->hcd.ops=&xhci_ops;
	xhci->hcd.data=xhci;
	xhci->hcd.dev=dev;
	strlcpy(xhci->hcd.bus.name,name,sizeof(xhci->hcd.bus.name));
	xhci->hcd.bus.busnum=-1;
	if(pdev){
		irq_flags=PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY;
		if(pdev->vendor==0x1b73&&(pdev->device==0x1000||pdev->device==0x1400))
			irq_flags=PCI_IRQ_LEGACY;
		r=usb_hcd_irq_register_pci(&xhci->irq,&xhci->hcd,pdev,irq_flags,xhci_irq_handler,xhci,name);
	}else r=usb_hcd_irq_register_of(&xhci->irq,&xhci->hcd,dev,0,xhci_irq_handler,xhci,name);
	if(r)return r;
	if((r=usb_register_hcd(&xhci->hcd))!=0){
		usb_hcd_irq_release(&xhci->irq);
		return r;
	}
	dev_verbose(dev,"xHCI init: HCD registered");
	xhci_enable_interrupts(xhci);
	return 0;
}

int xhci_controller_destroy(xhci_controller*xhci){
	bool isolated=false;
	int r;
	if(!xhci)return EINVAL;
	if(xhci->hcd.bus.registered){
		if((r=usb_unregister_hcd(&xhci->hcd))!=0)return r;
	}
	else if(xhci->op&&!xhci->dma_quiesced)xhci_stop(&xhci->hcd);
	/* An embedded DWC3 instance has no isolation owned by this object.  Keep
	 * its DMA allocations and make teardown retryable until Halted is observed. */
	if(!xhci->dma_quiesced&&!xhci->platform_resources&&!xhci->pci_enabled)
		return EBUSY;
	usb_hcd_irq_release(&xhci->irq);
	if(xhci->platform_resources){
		usb_hcd_resources_release(&xhci->resources);
		xhci->platform_resources=false;
		isolated=true;
	}
	if(xhci->pci_enabled&&xhci->pdev){
		pci_clear_master(xhci->pdev);
		pci_disable_device(xhci->pdev);
		xhci->pci_enabled=false;
		isolated=true;
	}
	if(isolated||xhci->dma_quiesced){
		xhci_free_quarantined_devices(xhci);
		xhci_free_controller_memory(xhci);
	}
	free(xhci->port_protocols);
	xhci->port_protocols=NULL;
	return 0;
}
