#define TAG "ohci-hcd"
#include"ohci-hcd.h"

int ohci_controller_init(
	ohci_controller*ohci,device*dev,pci_dev*pdev,
	void*base,size_t length,const char*name,bool big_endian_mmio,
	bool big_endian_desc,bool no_big_frame_no,unsigned port_override,
	bool remote_wakeup_connected
){
	uint32_t revision;
	uint32_t descriptor;
	unsigned irq_flags;
	int r;
	if(unlikely(!ohci))RET(EINVAL);
	memzero(ohci,sizeof(*ohci));
	ohci->dma_quiesced=true;
	if(unlikely(!base||length<0x58||!name||!name[0]))RET(EINVAL);
	ohci->dev=dev;
	ohci->pdev=pdev;
	ohci->base=base;
	ohci->length=length;
	ohci->big_endian_mmio=big_endian_mmio;
	ohci->big_endian_desc=big_endian_desc;
	ohci->no_big_frame_no=no_big_frame_no;
	ohci->remote_wakeup_connected=remote_wakeup_connected;
	ohci->amd756=pdev&&pdev->vendor==0x1022&&pdev->device==0x740c;
	revision=ohci_readl(ohci,OHCI_REG_REVISION);
	ohci->revision=revision&0xffU;
	if((ohci->revision&0xf0U)!=0x10U)RET(ENODEV);
	descriptor=ohci_readl(ohci,OHCI_REG_RH_DESCRIPTOR_A);
	if(descriptor==UINT32_MAX)RET(ENODEV);
	ohci->max_ports=port_override?:descriptor&0xffU;
	if(!ohci->max_ports||ohci->max_ports>OHCI_MAX_ROOT_PORTS||OHCI_REG_RH_PORT(ohci->max_ports)+4U>length)RET(ENODEV);
	ohci->hcca=dma_alloc_coherent(dev,sizeof(*ohci->hcca),&ohci->hcca_dma);
	if(!ohci->hcca)RET(ENOMEM);
	if(!ohci_dma32(ohci->hcca_dma,sizeof(*ohci->hcca))){
		r=EOVERFLOW;
		goto fail;
	}
	ohci_hcca_clear(ohci);
	strlcpy(ohci->hcd.bus.name,name,sizeof(ohci->hcd.bus.name));
	ohci->hcd.ops=&ohci_ops;
	ohci->hcd.dev=dev;
	ohci->hcd.data=ohci;
	if((r=usb_register_hcd(&ohci->hcd))!=0)goto fail;
	if(pdev){
		irq_flags=PCI_IRQ_LEGACY|PCI_IRQ_MSI;
		r=usb_hcd_irq_register_pci(&ohci->irq,&ohci->hcd,pdev,irq_flags,ohci_irq_handler,ohci,name);
	}else r=usb_hcd_irq_register_of(&ohci->irq,&ohci->hcd,dev,0,ohci_irq_handler,ohci,name);
	if(r){
		int cleanup=usb_unregister_hcd(&ohci->hcd);
		if(cleanup)r=cleanup;
		goto fail;
	}
	ohci->irq_ready=true;
	ohci_enable_interrupts(ohci);
	return 0;
fail:
	if(ohci->dma_quiesced&&ohci->hcca){
		dma_free_coherent(dev,sizeof(*ohci->hcca),ohci->hcca,ohci->hcca_dma);
		ohci->hcca=NULL;
	}
	return r;
}

int ohci_controller_destroy(ohci_controller*ohci){
	bool isolated=false;
	int r;
	if(!ohci)return EINVAL;
	if(ohci->hcd.bus.registered){
		if((r=usb_unregister_hcd(&ohci->hcd))!=0)return r;
	}
	else if(ohci->base&&!ohci->dma_quiesced)ohci_stop(&ohci->hcd);
	if(!ohci->dma_quiesced&&!ohci->platform_resources&&!ohci->pci_enabled)
		return EBUSY;
	usb_hcd_irq_release(&ohci->irq);
	if(ohci->platform_resources){
		r = usb_hcd_resources_release_checked(&ohci->resources);
		if (r)
			return r;
		ohci->platform_resources = false;
		isolated=true;
	}
	if(ohci->pci_enabled&&ohci->pdev){
		pci_clear_master(ohci->pdev);
		pci_disable_device(ohci->pdev);
		isolated=true;
	}
	if(ohci->dma_quiesced||isolated){
		ohci_free_quarantine(ohci);
		if(ohci->hcca)dma_free_coherent(ohci->dev,sizeof(*ohci->hcca),ohci->hcca,ohci->hcca_dma);
	}
	memzero(ohci,sizeof(*ohci));
	return 0;
}

int ohci_scan_ports(ohci_controller*ohci){
	int first_error=0;
	if(unlikely(!ohci||!ohci->hcd.bus.registered||!ohci->running))RET(ENODEV);
	if(!ohci->irq_ready)return 0;
	for(unsigned port=1;port<=ohci->max_ports;port++){
		usb_device*udev=NULL;
		usb_device*existing;
		usb_speed speed;
		uint32_t value=ohci_readl(ohci,OHCI_REG_RH_PORT(port));
		int r;
		if(value==UINT32_MAX)return first_error?:ENODEV;
		existing=usb_find_port_device(&ohci->hcd.bus,NULL,port);
		if(existing){
			if(
				(value&(OHCI_PORT_CONNECT|OHCI_PORT_ENABLE))==(OHCI_PORT_CONNECT|OHCI_PORT_ENABLE)&&
				!(value&OHCI_PORT_CONNECT_CHANGE)
			){
				if(value&OHCI_PORT_CHANGE_MASK)
					ohci_writel(ohci,OHCI_REG_RH_PORT(port),value&OHCI_PORT_CHANGE_MASK);
				usb_put_device(existing);
				continue;
			}
			r=usb_unregister_device(existing);
			usb_put_device(existing);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			value=ohci_readl(ohci,OHCI_REG_RH_PORT(port));
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(value&OHCI_PORT_CHANGE_MASK){
			ohci_writel(ohci,OHCI_REG_RH_PORT(port),value&OHCI_PORT_CHANGE_MASK);
			value=ohci_readl(ohci,OHCI_REG_RH_PORT(port));
			if(value==UINT32_MAX)return first_error?:ENODEV;
		}
		if(!(value&OHCI_PORT_CONNECT))continue;
		if((r=ohci_reset_root_port(ohci,port,&speed))!=0){
			if(r!=ENODEV&&!first_error)first_error=r;
			continue;
		}
		r=usb_enumerate_device(&ohci->hcd,NULL,port,speed,&udev);
		if(r&&!first_error)first_error=r;
	}
	return first_error;
}
