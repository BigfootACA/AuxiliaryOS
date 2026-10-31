/* SPDX-License-Identifier: GPL-2.0 */
#include<errno.h>
#include<kernel/pci/epc.h>
#include<kernel/pci/pci.h>
#include"dwc-ep.h"

/*
	The BAR mask lives in DBI2 and the type flags in DBI, as in the
	DesignWare endpoint programming model. The host assigns the address.
*/
int dwc_ep_config_bar(dwc_ep*ep,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags){
	unsigned offset;
	(void)function;
	(void)addr;
	if(!ep||!ep->dbi||!ep->dbi2||bar>=ep->epc.num_bars||!size)return EINVAL;
	offset=PCI_BASE_ADDRESS_0+bar*4U;
	if(offset>ep->dbi_size||4U>ep->dbi_size-offset)return EFAULT;
	if(offset>ep->dbi2_size||4U>ep->dbi2_size-offset)return EFAULT;
	if((flags&PCI_EPC_BAR_64BIT)&&
		(4U>ep->dbi_size-(offset+4U)||4U>ep->dbi2_size-(offset+4U)))return EFAULT;
	if(size&(size-1))return EINVAL;
	mmio_write32(ep->dbi2+offset,(uint32_t)(size-1U));
	mmio_write32(ep->dbi+offset,flags&(PCI_EPC_BAR_IO|PCI_EPC_BAR_MEM|
		PCI_EPC_BAR_64BIT|PCI_EPC_BAR_PREFETCH));
	if(flags&PCI_EPC_BAR_64BIT){
		mmio_write32(ep->dbi2+offset+4U,
			(uint32_t)((uint64_t)(size-1U)>>32));
		mmio_write32(ep->dbi+offset+4U,0);
	}
	return 0;
}

int dwc_ep_set_msi(dwc_ep*ep,uint64_t address,uint32_t data){
	if(!ep||!ep->dbi||!address)return EINVAL;
	if(DWC_EP_DBI_MSI_DATA+4U>ep->dbi_size)return EFAULT;
	mmio_write32(ep->dbi+DWC_EP_DBI_MSI_ADDR_LO,(uint32_t)address);
	mmio_write32(ep->dbi+DWC_EP_DBI_MSI_ADDR_HI,(uint32_t)(address>>32));
	mmio_write32(ep->dbi+DWC_EP_DBI_MSI_DATA,data);
	ep->msi_addr=address;
	ep->msi_data=data;
	return 0;
}
