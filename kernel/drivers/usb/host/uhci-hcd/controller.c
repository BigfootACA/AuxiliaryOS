/* SPDX-License-Identifier: GPL-2.0 */
/* Linux UHCI PCI discovery and root-hub enumeration adapted to this device core. */

#define TAG "uhci-hcd"
#include"uhci-hcd.h"

static unsigned uhci_count_ports(uhci_controller*uhci){
	unsigned available;
	if(uhci->length<=UHCI_REG_PORT(1))return 0;
	available=(unsigned)MIN((uhci->length-UHCI_REG_PORT(1))/2U,(size_t)UHCI_MAX_ROOT_PORTS);
	for(unsigned port=1;port<=available;port++){
		uint16_t status=uhci_readw(uhci,UHCI_REG_PORT(port));
		if(status==UINT16_MAX||!(status&UHCI_PORT_RESERVED_ONE))return port-1U;
	}
	return available;
}

static int uhci_alloc_terminal(uhci_controller*uhci){
	size_t size=sizeof(uhci_qh)+sizeof(uhci_td);
	uhci->terminal_block=dma_alloc_coherent(uhci->dev,size,&uhci->terminal_dma);
	if(!uhci->terminal_block)RET(ENOMEM);
	if(!uhci_dma32(uhci->terminal_dma,size))RET(EOVERFLOW);
	uhci->terminal_qh=uhci->terminal_block;
	uhci->terminal_td=(uhci_td*)((uint8_t*)uhci->terminal_block+sizeof(uhci_qh));
	uhci->terminal_qh->link=usb_cpu_to_le32(UHCI_LINK_TERMINATE);
	uhci->terminal_qh->element=usb_cpu_to_le32((uint32_t)(uhci->terminal_dma+sizeof(uhci_qh)));
	uhci->terminal_td->link=usb_cpu_to_le32(UHCI_LINK_TERMINATE);
	uhci->terminal_td->token=usb_cpu_to_le32(UHCI_TOKEN_IN|UHCI_TOKEN_DEVICE(0x7fU)|UHCI_TOKEN_LENGTH(0));
	dma_sync_single_for_device(uhci->dev,uhci->terminal_dma,size,DMA_BIDIRECTIONAL);
	return 0;
}

int uhci_controller_init(uhci_controller*uhci,device*dev,pci_dev*pdev,void*base,size_t length,const char*name){
	unsigned irq_flags;
	int r;
	if(unlikely(!uhci))RET(EINVAL);
	memzero(uhci,sizeof(*uhci));
	uhci->dma_quiesced=true;
	if(unlikely(!dev||!base||length<UHCI_REG_PORT(2)+2U||!name||!name[0]))RET(EINVAL);
	uhci->dev=dev;
	uhci->pdev=pdev;
	uhci->base=base;
	uhci->length=length;
	uhci->oc_low=pdev&&(pdev->vendor==0x1106U||pdev->vendor==0x1d17U);
	uhci->wait_for_hp=pdev&&pdev->vendor==0x103cU;
	uhci->max_ports=uhci_count_ports(uhci);
	if(!uhci->max_ports)RET(ENODEV);
	uhci->frame_list=dma_alloc_coherent(dev,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list),&uhci->frame_dma);
	if(!uhci->frame_list)RET(ENOMEM);
	if(!uhci_dma32(uhci->frame_dma,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list))||(uhci->frame_dma&(PAGE_SIZE-1U))){
		r=EOVERFLOW;
		goto fail;
	}
	if((r=uhci_alloc_terminal(uhci))!=0)goto fail;
	uhci_frame_list_clear(uhci);
	strlcpy(uhci->hcd.bus.name,name,sizeof(uhci->hcd.bus.name));
	uhci->hcd.ops=&uhci_ops;
	uhci->hcd.dev=dev;
	uhci->hcd.data=uhci;
	if((r=usb_register_hcd(&uhci->hcd))!=0)goto fail;
	if(pdev){
		irq_flags=PCI_IRQ_LEGACY|PCI_IRQ_MSI;
		r=usb_hcd_irq_register_pci(&uhci->irq,&uhci->hcd,pdev,irq_flags,uhci_irq_handler,uhci,name);
	}else r=ENOTSUP;
	if(r){
		int cleanup=usb_unregister_hcd(&uhci->hcd);
		if(cleanup)r=cleanup;
		goto fail;
	}
	uhci->irq_ready=true;
	uhci_enable_interrupts(uhci);
	return 0;
fail:
	if(uhci->dma_quiesced&&uhci->frame_list){
		if(uhci->terminal_block)
			dma_free_coherent(dev,sizeof(uhci_qh)+sizeof(uhci_td),uhci->terminal_block,uhci->terminal_dma);
		dma_free_coherent(dev,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list),uhci->frame_list,uhci->frame_dma);
		uhci->frame_list=NULL;
	}
	return r;
}

int uhci_controller_destroy(uhci_controller*uhci){
	bool isolated=false;
	int r;
	if(!uhci)return EINVAL;
	if(uhci->hcd.bus.registered){
		if((r=usb_unregister_hcd(&uhci->hcd))!=0)return r;
	}else if(uhci->base&&!uhci->dma_quiesced)uhci_stop(&uhci->hcd);
	if(!uhci->dma_quiesced&&!uhci->pci_enabled)return EBUSY;
	usb_hcd_irq_release(&uhci->irq);
	if(uhci->pci_enabled&&uhci->pdev){
		pci_clear_master(uhci->pdev);
		pci_disable_device(uhci->pdev);
		isolated=true;
	}
	if((uhci->dma_quiesced||isolated)&&uhci->frame_list)
		dma_free_coherent(uhci->dev,UHCI_NUM_FRAMES*sizeof(*uhci->frame_list),uhci->frame_list,uhci->frame_dma);
	if((uhci->dma_quiesced||isolated)&&uhci->terminal_block)
		dma_free_coherent(uhci->dev,sizeof(uhci_qh)+sizeof(uhci_td),uhci->terminal_block,uhci->terminal_dma);
	memzero(uhci,sizeof(*uhci));
	return 0;
}

int uhci_scan_ports(uhci_controller*uhci){
	int first_error=0;
	if(unlikely(!uhci||!uhci->hcd.bus.registered||!uhci->running))RET(ENODEV);
	if(!uhci->irq_ready)return 0;
	for(unsigned port=1;port<=uhci->max_ports;port++){
		usb_device*udev=NULL;
		usb_device*existing;
		usb_speed speed;
		uint16_t value=uhci_readw(uhci,UHCI_REG_PORT(port));
		int r;
		if(value==UINT16_MAX)return first_error?:ENODEV;
		existing=usb_find_port_device(&uhci->hcd.bus,NULL,port);
		if(existing){
			if(
				(value&(UHCI_PORT_CONNECT|UHCI_PORT_ENABLE))==(UHCI_PORT_CONNECT|UHCI_PORT_ENABLE)&&
				!(value&UHCI_PORT_CONNECT_CHANGE)
			){
				if(value&UHCI_PORT_CHANGE_MASK){
					uint16_t neutral=value&~(UHCI_PORT_CHANGE_MASK|UHCI_PORT_WRITE_ZERO);
					uhci_writew(uhci,UHCI_REG_PORT(port),neutral|(value&UHCI_PORT_CHANGE_MASK));
				}
				usb_put_device(existing);
				continue;
			}
			r=usb_unregister_device(existing);
			usb_put_device(existing);
			if(r){
				if(!first_error)first_error=r;
				continue;
			}
			value=uhci_readw(uhci,UHCI_REG_PORT(port));
			if(value==UINT16_MAX)return first_error?:ENODEV;
		}
		if(value&UHCI_PORT_CHANGE_MASK){
			uint16_t neutral=value&~(UHCI_PORT_CHANGE_MASK|UHCI_PORT_WRITE_ZERO);
			uhci_writew(uhci,UHCI_REG_PORT(port),neutral|(value&UHCI_PORT_CHANGE_MASK));
			value=uhci_readw(uhci,UHCI_REG_PORT(port));
			if(value==UINT16_MAX)return first_error?:ENODEV;
		}
		if(!(value&UHCI_PORT_CONNECT))continue;
		if((r=uhci_reset_root_port(uhci,port,&speed))!=0){
			if(r!=ENODEV&&!first_error)first_error=r;
			continue;
		}
		r=usb_enumerate_device(&uhci->hcd,NULL,port,speed,&udev);
		if(r&&!first_error)first_error=r;
	}
	return first_error;
}
