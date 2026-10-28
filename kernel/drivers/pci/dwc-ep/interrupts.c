/* SPDX-License-Identifier: GPL-2.0 */
#include<errno.h>
#include"dwc-ep.h"

int dwc_ep_raise_irq(dwc_ep*ep,uint8_t function,
	enum pci_epc_irq_type type,uint16_t vector){
	uint32_t data;
	(void)function;
	if(!ep||!ep->link_up||!ep->msi_addr||type!=PCI_EPC_IRQ_MSI)return ENOTSUP;
	data=ep->msi_data|vector;
	mmio_write32(ep->dbi+DWC_EP_DBI_MSI_DATA,data);
	return 0;
}
