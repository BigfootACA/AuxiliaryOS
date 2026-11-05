#define TAG "ehci-hcd"
#include"ehci-hcd.h"

int ehci_controller_init(
	ehci_controller*ehci,device*dev,pci_dev*pdev,
	void*base,size_t length,const char*name,bool big_endian_mmio,
	bool big_endian_desc,bool has_tt,bool is_aspeed,
	int(*reset_done)(ehci_controller*ehci),const ehci_io*io
){
	uint32_t capbase;
	unsigned irq_flags;
	unsigned caplength;
	int r;
	if(unlikely(!ehci))RET(EINVAL);
	memzero(ehci,sizeof(*ehci));
	ehci->dma_quiesced=true;
	if(unlikely(!base||length<0x48||!name||!name[0]))RET(EINVAL);
	if(io){
		if(!io->read32||!io->write32)RET(EINVAL);
		ehci->io=*io;
	}
	ehci->dev=dev;
	ehci->pdev=pdev;
	ehci->base=base;
	ehci->length=length;
	ehci->big_endian_mmio=big_endian_mmio;
	ehci->big_endian_desc=big_endian_desc;
	ehci->has_tt=has_tt;
	ehci->is_aspeed=is_aspeed;
	ehci->reset_done=reset_done;
	capbase=ehci_cap_readl(ehci,EHCI_CAP_LENGTH);
	if(capbase==UINT32_MAX)RET(ENODEV);
	caplength=capbase&0xffU;
	ehci->version=(uint16_t)(capbase>>16);
	if(caplength<0x10||caplength>length-0x48||ehci->version<0x90)RET(ENODEV);
	ehci->hcs_params=ehci_cap_readl(ehci,EHCI_CAP_HCS_PARAMS);
	ehci->hcc_params=ehci_cap_readl(ehci,EHCI_CAP_HCC_PARAMS);
	if(ehci->hcs_params==UINT32_MAX||ehci->hcc_params==UINT32_MAX)RET(ENODEV);
	if(pdev){
		ehci->force_31bit_dma=pdev->vendor==PCI_VENDOR_ID_NVIDIA&&
			(pdev->device==0x003c||pdev->device==0x005b||
			pdev->device==0x00d8||pdev->device==0x00e8);
		ehci->use_dummy_qh=
			(pdev->vendor==PCI_VENDOR_ID_AMD&&pdev->device==0x7808)||
			(pdev->vendor==PCI_VENDOR_ID_ATI&&pdev->device==0x4396);
		ehci->frame_index_bug=pdev->vendor==PCI_VENDOR_ID_NETMOS;
		ehci->is_aspeed|=pdev->vendor==PCI_VENDOR_ID_ASPEED&&pdev->device==0x2603;
		ehci->quark=pdev->vendor==PCI_VENDOR_ID_INTEL&&
			pdev->device==0x0939;
		ehci->has_tt|=
			(pdev->vendor==PCI_VENDOR_ID_INTEL&&pdev->device==PCI_DEVICE_ID_INTEL_CE4100_USB)||
			(pdev->vendor==PCI_VENDOR_ID_TDI&&pdev->device==PCI_DEVICE_ID_TDI_EHCI);
	}
	ehci->max_ports=ehci->hcs_params&0xfU;
	ehci->op=ehci->base+caplength;
	if(!ehci->max_ports||ehci->max_ports>EHCI_MAX_ROOT_PORTS||caplength+EHCI_OP_PORTSC(ehci->max_ports)+4U>length)RET(ENODEV);
	ehci->async_head=dma_alloc_coherent(dev,PAGE_SIZE,&ehci->async_dma);
	ehci->periodic=dma_alloc_coherent(dev,PAGE_SIZE,&ehci->periodic_dma);
	if(!ehci->async_head||!ehci->periodic){
		r=ENOMEM;
		goto fail;
	}
	ehci->segment=(uint32_t)(ehci->async_dma>>32);
	ehci->dummy=(ehci_qh*)((uint8_t*)ehci->async_head+sizeof(ehci_qh));
	ehci->dummy_dma=ehci->async_dma+sizeof(ehci_qh);
	if(!ehci_schedule_dma(ehci,ehci->async_dma,PAGE_SIZE)||!ehci_schedule_dma(ehci,ehci->periodic_dma,PAGE_SIZE)){
		r=EOVERFLOW;
		goto fail;
	}
	ehci_init_schedules(ehci);
	strlcpy(ehci->hcd.bus.name,name,sizeof(ehci->hcd.bus.name));
	ehci->hcd.ops=&ehci_ops;
	ehci->hcd.dev=dev;
	ehci->hcd.data=ehci;
	if((r=usb_register_hcd(&ehci->hcd))!=0)goto fail;
	if(pdev){
		irq_flags=PCI_IRQ_LEGACY|PCI_IRQ_MSI;
		r=usb_hcd_irq_register_pci(&ehci->irq,&ehci->hcd,pdev,irq_flags,ehci_irq_handler,ehci,name);
	}else r=usb_hcd_irq_register_of(&ehci->irq,&ehci->hcd,dev,0,ehci_irq_handler,ehci,name);
	if(r){
		int cleanup=usb_unregister_hcd(&ehci->hcd);
		if(cleanup)r=cleanup;
		goto fail;
	}
	ehci->irq_ready=true;
	ehci_enable_interrupts(ehci);
	return 0;
fail:
	if(ehci->dma_quiesced){
		if(ehci->periodic)dma_free_coherent(dev,PAGE_SIZE,ehci->periodic,ehci->periodic_dma);
		if(ehci->async_head)dma_free_coherent(dev,PAGE_SIZE,ehci->async_head,ehci->async_dma);
		ehci->periodic=NULL;
		ehci->async_head=NULL;
	}
	return r;
}

int ehci_controller_destroy(ehci_controller*ehci){
	bool isolated=false;
	int r;
	if(!ehci)return EINVAL;
	if(ehci->hcd.bus.registered){
		if((r=usb_unregister_hcd(&ehci->hcd))!=0)return r;
	}
	else if(ehci->op&&!ehci->dma_quiesced)
		ehci_stop(&ehci->hcd);
	if(!ehci->dma_quiesced&&!ehci->platform_resources&&!ehci->pci_enabled)
		return EBUSY;
	usb_hcd_irq_release(&ehci->irq);
	if(ehci->platform_resources){
		r = usb_hcd_resources_release_checked(&ehci->resources);
		if (r)
			return r;
		ehci->platform_resources = false;
		isolated=true;
	}
	if(ehci->pci_enabled&&ehci->pdev){
		pci_clear_master(ehci->pdev);
		pci_disable_device(ehci->pdev);
		isolated=true;
	}
	if(ehci->dma_quiesced||isolated){
		ehci_free_quarantine(ehci);
		if(ehci->periodic)dma_free_coherent(ehci->dev,PAGE_SIZE,ehci->periodic,ehci->periodic_dma);
		if(ehci->async_head)dma_free_coherent(ehci->dev,PAGE_SIZE,ehci->async_head,ehci->async_dma);
	}
	memzero(ehci,sizeof(*ehci));
	return 0;
}

int ehci_scan_ports(ehci_controller*ehci){
	int first_error=0;
	if(unlikely(!ehci||!ehci->hcd.bus.registered||!ehci->running))RET(ENODEV);
	if(!ehci->irq_ready)return 0;
	for(unsigned port=1;port<=ehci->max_ports;port++){
		usb_device*udev=NULL;
		usb_device*existing;
		usb_speed speed=USB_SPEED_HIGH;
		uint32_t value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
		int r;
		if(value==UINT32_MAX)return first_error?:ENODEV;
		existing=usb_find_port_device(&ehci->hcd.bus,NULL,port);
		if(existing){
			if(
				(value&(EHCI_PORT_CONNECT|EHCI_PORT_ENABLE))==(EHCI_PORT_CONNECT|EHCI_PORT_ENABLE)&&
					!(value&EHCI_PORT_CONNECT_CHANGE)&&
					(ehci->has_tt||!(value&EHCI_PORT_OWNER))
			){
				if(value&EHCI_PORT_CHANGE_MASK)
					ehci_writel(ehci,EHCI_OP_PORTSC(port),EHCI_PORT_NEUTRAL(value)|(value&EHCI_PORT_CHANGE_MASK));
				usb_put_device(existing);
				continue;
			}
			r=usb_unregister_device(existing);
			usb_put_device(existing);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(value&EHCI_PORT_CHANGE_MASK){
			ehci_writel(ehci,EHCI_OP_PORTSC(port),EHCI_PORT_NEUTRAL(value)|(value&EHCI_PORT_CHANGE_MASK));
			value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(!(value&EHCI_PORT_CONNECT)||(!ehci->has_tt&&(value&EHCI_PORT_OWNER)))continue;
		/* K-state is low speed; a full-speed device also fails EHCI reset. */
		if(!ehci->has_tt&&(value&EHCI_PORT_LINE_STATUS)==BIT(10)){
			ehci_writel(ehci,EHCI_OP_PORTSC(port),EHCI_PORT_NEUTRAL(value)|EHCI_PORT_OWNER);
			continue;
		}
		if((r=ehci_reset_root_port(ehci,port))!=0){
			if(r!=ENODEV&&!first_error)first_error=r;
			continue;
		}
		if(ehci->has_tt){
			value=ehci_readl(ehci,EHCI_OP_PORTSC(port));
			if(value==UINT32_MAX)return first_error?:ENODEV;
			if((value&EHCI_PORT_SPEED_MASK)==EHCI_PORT_SPEED_LOW)speed=USB_SPEED_LOW;
			else if(!(value&EHCI_PORT_SPEED_MASK))speed=USB_SPEED_FULL;
		}
		r=usb_enumerate_device(&ehci->hcd,NULL,port,speed,&udev);
		if(r&&!first_error)first_error=r;
	}
	return first_error;
}
