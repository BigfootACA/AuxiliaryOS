/* SPDX-License-Identifier: GPL-2.0 */
#include<errno.h>
#include<string.h>
#include"dwc-ep.h"

static uint8_t*atu_region(dwc_ep*ep,unsigned region){
	return ep->atu+region*0x200U;
}

int dwc_ep_map(dwc_ep*ep,uint8_t function,uint64_t cpu,uint64_t pci,size_t size){
	dwc_ep_region*region=NULL;
	uint8_t*base;
	uint64_t limit;
	unsigned slot;
	(void)function;
	if(!ep||!ep->atu||!cpu||!pci||!size||(cpu&3U)||(pci&3U)||(size&3U))
		return EINVAL;
	if(cpu>UINT64_MAX-(size-1U)||pci>UINT64_MAX-(size-1U))return EOVERFLOW;
	for(slot=0;slot<ep->num_ib_windows&&slot<PCI_EPC_MAX_WINDOWS;slot++)
		if(!ep->inbound[slot].used){
			region=&ep->inbound[slot];
			break;
		}
	if(!region)return ENOSPC;
	for(unsigned i=0;i<PCI_EPC_MAX_WINDOWS;i++){
		dwc_ep_region*r=&ep->inbound[i];
		if(!r->used)continue;
		if(cpu<r->cpu+r->size&&r->cpu<cpu+size)return EEXIST;
		if(pci<r->pci+r->size&&r->pci<pci+size)return EEXIST;
	}
	base=atu_region(ep,slot);
	if((size_t)(base-ep->atu)+0x1cU>ep->atu_size)return EFAULT;
	limit=cpu+size-1U;
	mmio_write32(base+DWC_EP_ATU_CTRL2,0);
	mmio_write32(base+DWC_EP_ATU_LOWER_TARGET,(uint32_t)pci);
	mmio_write32(base+DWC_EP_ATU_UPPER_TARGET,(uint32_t)(pci>>32));
	mmio_write32(base+DWC_EP_ATU_LOWER_BASE,(uint32_t)cpu);
	mmio_write32(base+DWC_EP_ATU_UPPER_BASE,(uint32_t)(cpu>>32));
	mmio_write32(base+DWC_EP_ATU_LIMIT,(uint32_t)limit);
	mmio_write32(base+DWC_EP_ATU_CTRL1,DWC_EP_ATU_TYPE_MEM);
	mmio_write32(base+DWC_EP_ATU_CTRL2,DWC_EP_ATU_TYPE_MEM|DWC_EP_ATU_ENABLE);
	*region=(dwc_ep_region){.pci=pci,.cpu=cpu,.size=size,.atu=slot,.used=true};
	if(slot>=ep->inbound_count)ep->inbound_count=slot+1U;
	return 0;
}

int dwc_ep_unmap(dwc_ep*ep,uint8_t function,uint64_t cpu){
	(void)function;
	if(!ep||!cpu)return EINVAL;
	unsigned last=0;
	for(unsigned i=0;i<ep->inbound_count;i++){
		dwc_ep_region*r=&ep->inbound[i];
		if(!r->used||r->cpu!=cpu)continue;
		mmio_write32(atu_region(ep,r->atu)+DWC_EP_ATU_CTRL2,0);
		memzero(r,sizeof(*r));
		for(unsigned j=i;j<ep->inbound_count;j++)
			if(ep->inbound[j].used)last=j+1U;
		ep->inbound_count=last;
		return 0;
	}
	return ENOENT;
}
