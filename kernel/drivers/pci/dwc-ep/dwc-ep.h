/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_PCI_DWC_EP_H
#define _KERNEL_PCI_DWC_EP_H

#include<kernel/pci/epc.h>
#include<kernel/mm/mmio.h>

#define DWC_EP_DBI_MSI_ADDR_LO 0x830U
#define DWC_EP_DBI_MSI_ADDR_HI 0x834U
#define DWC_EP_DBI_MSI_DATA 0x838U

#define DWC_EP_ATU_VIEWPORT 0x900U
#define DWC_EP_ATU_CTRL1 0x000U
#define DWC_EP_ATU_CTRL2 0x004U
#define DWC_EP_ATU_LOWER_BASE 0x008U
#define DWC_EP_ATU_UPPER_BASE 0x00cU
#define DWC_EP_ATU_LIMIT 0x010U
#define DWC_EP_ATU_LOWER_TARGET 0x014U
#define DWC_EP_ATU_UPPER_TARGET 0x018U
#define DWC_EP_ATU_ENABLE BIT(31)
#define DWC_EP_ATU_TYPE_MEM 0U

typedef struct dwc_ep_region{
	uint64_t pci;
	uint64_t cpu;
	size_t size;
	unsigned atu;
	bool used;
}dwc_ep_region;

typedef struct dwc_ep{
	pci_epc epc;
	uint8_t*dbi;
	size_t dbi_size;
	uint8_t*dbi2;
	size_t dbi2_size;
	uint8_t*atu;
	size_t atu_size;
	dwc_ep_region inbound[PCI_EPC_MAX_WINDOWS];
	unsigned inbound_count;
	uint64_t msi_addr;
	uint32_t msi_data;
	unsigned max_functions;
	unsigned num_ob_windows;
	unsigned num_ib_windows;
	bool link_up;
}dwc_ep;

extern int dwc_ep_init(dwc_ep*ep,device*dev,const char*name,void*dbi,size_t dbi_size,
	void*dbi2,size_t dbi2_size,void*atu,size_t atu_size,
	unsigned num_ob_windows,unsigned num_ib_windows);
extern void dwc_ep_clear(dwc_ep*ep);
extern int dwc_ep_config_bar(dwc_ep*ep,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags);
extern int dwc_ep_map(dwc_ep*ep,uint8_t function,uint64_t cpu,uint64_t pci,size_t size);
extern int dwc_ep_unmap(dwc_ep*ep,uint8_t function,uint64_t cpu);
extern int dwc_ep_set_msi(dwc_ep*ep,uint64_t address,uint32_t data);
extern int dwc_ep_raise_irq(dwc_ep*ep,uint8_t function,
	enum pci_epc_irq_type type,uint16_t vector);
extern int dwc_ep_link_up(dwc_ep*ep,bool up);

#endif
