/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "dwc-pcie-ep"
#include<errno.h>
#include<string.h>
#include<kernel/pci/epc.h>
#include<kernel/core/log.h>
#include"dwc-ep.h"

static int dwc_ep_epc_set_bar(pci_epc*epc,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags){
	return dwc_ep_config_bar(epc->private,function,bar,addr,size,flags);
}

static int dwc_ep_epc_map(pci_epc*epc,uint8_t function,uint64_t addr,
	uint64_t pci_addr,size_t size){
	return dwc_ep_map(epc->private,function,addr,pci_addr,size);
}

static int dwc_ep_epc_unmap(pci_epc*epc,uint8_t function,uint64_t addr){
	return dwc_ep_unmap(epc->private,function,addr);
}

static int dwc_ep_epc_irq(pci_epc*epc,uint8_t function,
	enum pci_epc_irq_type type,uint16_t vector){
	return dwc_ep_raise_irq(epc->private,function,type,vector);
}

static int dwc_ep_epc_start(pci_epc*epc){
	return dwc_ep_link_up(epc->private,true);
}

static void dwc_ep_epc_stop(pci_epc*epc){
	(void)dwc_ep_link_up(epc->private,false);
}

static const pci_epc_ops dwc_ep_ops={
	.set_bar=dwc_ep_epc_set_bar,
	.map_addr=dwc_ep_epc_map,
	.unmap_addr=dwc_ep_epc_unmap,
	.raise_irq=dwc_ep_epc_irq,
	.start=dwc_ep_epc_start,
	.stop=dwc_ep_epc_stop,
};

int dwc_ep_init(dwc_ep*ep,device*dev,const char*name,void*dbi,size_t dbi_size,
	void*dbi2,size_t dbi2_size,void*atu,size_t atu_size,
	unsigned num_ob_windows,unsigned num_ib_windows){
	if(!ep)return EINVAL;
	memzero(ep,sizeof(*ep));
	if(!name||!*name||!dbi||!dbi2||!atu||!dbi_size||!dbi2_size||!atu_size||
		!num_ib_windows||num_ib_windows>PCI_EPC_MAX_WINDOWS)return EINVAL;
	ep->dbi=dbi,ep->dbi_size=dbi_size;
	ep->dbi2=dbi2,ep->dbi2_size=dbi2_size;
	ep->atu=atu,ep->atu_size=atu_size;
	ep->max_functions=1;
	ep->num_ob_windows=num_ob_windows;
	ep->num_ib_windows=num_ib_windows;
	ep->epc=(pci_epc){
		.name=name,.dev=dev,.ops=&dwc_ep_ops,.private=ep,
		.max_functions=ep->max_functions,.num_bars=PCI_EPC_MAX_BARS,
		.bar_flags={PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT,
			PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT,
			PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM},
	};
	return 0;
}

void dwc_ep_clear(dwc_ep*ep){
	if(!ep)return;
	if(ep->epc.registered)(void)pci_epc_unregister(&ep->epc);
	memzero(ep,sizeof(*ep));
}

int dwc_ep_link_up(dwc_ep*ep,bool up){
	if(!ep)return EINVAL;
	ep->link_up=up;
	return 0;
}
