// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/pci/dwc-ep/dwc-ep.h"
#include<errno.h>
#include<string.h>
#include<kernel/pci/pci.h>
#undef TAG
#define TAG "dwc-pcie-ep-test"
#include<kernel/tests/selftest.h>

static dwc_ep dwc_state;
static uint8_t dwc_dbi[0x1000];
static uint8_t dwc_dbi2[0x1000];
static uint8_t dwc_atu[0x800];

static dwc_ep* dwc_setup(unsigned ob,unsigned ib){
	memzero(&dwc_state,sizeof(dwc_state));
	memzero(dwc_dbi,sizeof(dwc_dbi));
	memzero(dwc_dbi2,sizeof(dwc_dbi2));
	memzero(dwc_atu,sizeof(dwc_atu));
	if(dwc_ep_init(&dwc_state,NULL,"dwc-pcie-ep-test",dwc_dbi,sizeof(dwc_dbi),
		dwc_dbi2,sizeof(dwc_dbi2),dwc_atu,sizeof(dwc_atu),ob,ib))return NULL;
	return &dwc_state;
}

static void dwc_init_cases(unsigned*passed,unsigned*failed){
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: dwc-ep: %s",what);}}while(0)
	check(dwc_setup(2,2)!=NULL,"accepts a DBI, DBI2 and iATU backed endpoint");
	check(dwc_state.epc.num_bars==PCI_EPC_MAX_BARS&&dwc_state.epc.max_functions==1,
		"exposes the BARs of a single function");
	check(dwc_state.epc.ops&&dwc_state.epc.ops->set_bar&&dwc_state.epc.ops->map_addr&&
		dwc_state.epc.ops->raise_irq,"publishes the EPC operations");
	check(!dwc_setup(2,0),"rejects an endpoint without inbound windows");
	check(!dwc_setup(2,PCI_EPC_MAX_WINDOWS+1U),"rejects too many inbound windows");
	dwc_ep_clear(&dwc_state);
	check(!dwc_state.epc.ops&&!dwc_state.dbi,"clears the endpoint state");
	#undef check
}

static void dwc_bar_cases(unsigned*passed,unsigned*failed){
	dwc_ep*ep=dwc_setup(2,2);
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: dwc-ep: %s",what);}}while(0)
	if(!ep){check(false,"builds the BAR endpoint");return;}
	check(dwc_ep_config_bar(ep,0,0,0,0x10000,PCI_EPC_BAR_MEM)==0,
		"programs a 32-bit memory BAR");
	check(mmio_read32(dwc_dbi2+PCI_BASE_ADDRESS_0)==0xffffU,
		"writes the BAR mask from the size");
	check(mmio_read32(dwc_dbi+PCI_BASE_ADDRESS_0)==PCI_EPC_BAR_MEM,
		"writes the BAR type to DBI");
#if WORD_SIZE==8
	check(dwc_ep_config_bar(ep,0,1,0,0x100000000ULL,PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT)==0,
		"programs a 64-bit memory BAR");
	check(mmio_read32(dwc_dbi2+PCI_BASE_ADDRESS_0+4U)==0xffffffffU&&
		mmio_read32(dwc_dbi2+PCI_BASE_ADDRESS_0+8U)==0U,
		"writes both halves of the 64-bit BAR mask");
	check(mmio_read32(dwc_dbi+PCI_BASE_ADDRESS_0+4U)==
		(PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT)&&
		mmio_read32(dwc_dbi+PCI_BASE_ADDRESS_0+8U)==0,
		"marks the upper half of the 64-bit BAR");
#endif
	check(dwc_ep_config_bar(ep,0,0,0,0x1000,1U<<5)==0&&
		mmio_read32(dwc_dbi+PCI_BASE_ADDRESS_0)==0,
		"drops unknown BAR flags before writing DBI");
	check(dwc_ep_config_bar(ep,0,0,0,0x1234,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a BAR size that is not a power of two");
	check(dwc_ep_config_bar(ep,0,PCI_EPC_MAX_BARS,0,0x1000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a BAR past the controller");
	check(dwc_ep_config_bar(ep,0,0,0,0x1000,PCI_EPC_BAR_MEM)==0,
		"reprograms a BAR");
	check(dwc_ep_set_msi(ep,0xfee00000,0x4000)==0&&
		mmio_read32(dwc_dbi+DWC_EP_DBI_MSI_ADDR_LO)==0xfee00000&&
		mmio_read32(dwc_dbi+DWC_EP_DBI_MSI_ADDR_HI)==0&&
		mmio_read32(dwc_dbi+DWC_EP_DBI_MSI_DATA)==0x4000,
		"writes the MSI address and data");
	check(dwc_ep_set_msi(ep,0,0x4000)==EINVAL,"rejects an empty MSI address");
	check(dwc_ep_set_msi(ep,0x100000000ULL,0x4001)==0&&
		mmio_read32(dwc_dbi+DWC_EP_DBI_MSI_ADDR_HI)==1,
		"keeps the upper MSI address bits");
	dwc_ep_clear(ep);
	#undef check
}

static void dwc_atu_cases(unsigned*passed,unsigned*failed){
	dwc_ep*ep=dwc_setup(2,2);
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: dwc-ep: %s",what);}}while(0)
	if(!ep){check(false,"builds the iATU endpoint");return;}
	check(dwc_ep_map(ep,0,0x80000000,0x90000000,0x10000)==0,
		"maps an inbound window");
	check(mmio_read32(dwc_atu+DWC_EP_ATU_LOWER_TARGET)==0x90000000&&
		mmio_read32(dwc_atu+DWC_EP_ATU_UPPER_TARGET)==0&&
		mmio_read32(dwc_atu+DWC_EP_ATU_LOWER_BASE)==0x80000000&&
		mmio_read32(dwc_atu+DWC_EP_ATU_UPPER_BASE)==0&&
		mmio_read32(dwc_atu+DWC_EP_ATU_LIMIT)==0x8000ffffU,
		"programs the iATU target, base and limit");
	check(mmio_read32(dwc_atu+DWC_EP_ATU_CTRL2)==(DWC_EP_ATU_TYPE_MEM|DWC_EP_ATU_ENABLE),
		"enables the inbound memory region");
	check(dwc_ep_map(ep,0,0x80004000,0xa0000000,0x1000)==EEXIST,
		"rejects an overlapping CPU window");
	check(dwc_ep_map(ep,0,0x81000000,0x90004000,0x1000)==EEXIST,
		"rejects an overlapping PCI window");
	check(dwc_ep_map(ep,0,0x81000000,0xa0000000,0x1000)==0,
		"maps a second window in the next slot");
	check(mmio_read32(dwc_atu+0x200+DWC_EP_ATU_LOWER_TARGET)==0xa0000000,
		"uses the second iATU region");
	check(dwc_ep_map(ep,0,0x82000000,0xb0000000,0x1000)==ENOSPC,
		"reports an exhausted inbound window set");
	check(dwc_ep_map(ep,0,0x83000001,0xc0000000,0x1000)==EINVAL&&
		dwc_ep_map(ep,0,0xc0000000,0xd0000001,0x1000)==EINVAL,
		"rejects an unaligned inbound window");
	check(dwc_ep_map(ep,0,0x80000000,0xe0000000,0)==EINVAL,
		"rejects an empty inbound window");
	check(dwc_ep_map(ep,0,UINT64_MAX-0xfffU,0xf0000000,0x2000)==EOVERFLOW,
		"rejects an inbound window that wraps the CPU address space");
	check(dwc_ep_unmap(ep,0,0x80000000)==0&&
		!mmio_read32(dwc_atu+DWC_EP_ATU_CTRL2),
		"disables a released inbound window");
	check(dwc_ep_unmap(ep,0,0x80000000)==ENOENT,"rejects releasing an empty window");
	check(dwc_ep_map(ep,0,0x90000000,0x91000000,0x10000)==0&&
		mmio_read32(dwc_atu+DWC_EP_ATU_LOWER_TARGET)==0x91000000,
		"reuses the freed iATU slot");
	check(dwc_ep_unmap(ep,0,0x81000000)==0&&
		dwc_ep_map(ep,0,0xa0000000,0xb0000000,0x1000)==0&&
		mmio_read32(dwc_atu+0x200+DWC_EP_ATU_LOWER_TARGET)==0xb0000000,
		"reuses the second freed iATU slot");
	dwc_ep_clear(ep);
	#undef check
}

static void dwc_irq_cases(unsigned*passed,unsigned*failed){
	dwc_ep*ep=dwc_setup(1,1);
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: dwc-ep: %s",what);}}while(0)
	if(!ep){check(false,"builds the IRQ endpoint");return;}
	check(dwc_ep_set_msi(ep,0xfee00000,0x4000)==0,"arms MSI");
	check(dwc_ep_raise_irq(ep,0,PCI_EPC_IRQ_MSI,3)==ENOTSUP,
		"refuses to signal before the link is up");
	check(dwc_ep_link_up(ep,true)==0&&ep->link_up,"reports a link up event");
	check(dwc_ep_raise_irq(ep,0,PCI_EPC_IRQ_MSI,3)==0&&
		mmio_read32(dwc_dbi+DWC_EP_DBI_MSI_DATA)==(0x4000|3),
		"delivers an MSI with its vector");
	check(dwc_ep_raise_irq(ep,0,PCI_EPC_IRQ_MSIX,3)==ENOTSUP,
		"rejects MSI-X before it is implemented");
	check(dwc_ep_raise_irq(ep,0,PCI_EPC_IRQ_LEGACY,0)==ENOTSUP,
		"rejects legacy interrupts");
	check(dwc_ep_link_up(ep,false)==0&&!ep->link_up,"reports a link down event");
	check(dwc_ep_raise_irq(ep,0,PCI_EPC_IRQ_MSI,3)==ENOTSUP,
		"refuses to signal after the link goes down");
	check(dwc_ep_raise_irq(NULL,0,PCI_EPC_IRQ_MSI,0)==ENOTSUP,
		"rejects an endpoint without state");
	dwc_ep_clear(ep);
	#undef check
}

static void dwc_unwind_cases(unsigned*passed,unsigned*failed){
	dwc_ep ep;
	int r;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: dwc-ep: %s",what);}}while(0)
	memzero(&ep,sizeof(ep));
	r=dwc_ep_init(&ep,NULL,"dwc-pcie-ep-unwind",dwc_dbi,sizeof(dwc_dbi),
		dwc_dbi2,sizeof(dwc_dbi2),dwc_atu,sizeof(dwc_atu),1,1);
	check(r==0,"initializes the unwind endpoint");
	r=dwc_ep_init(&ep,NULL,"dwc-pcie-ep-unwind",dwc_dbi,sizeof(dwc_dbi),
		NULL,sizeof(dwc_dbi2),dwc_atu,sizeof(dwc_atu),1,1);
	check(r==EINVAL&&!ep.dbi&&!ep.dbi2&&!ep.atu&&!ep.epc.ops,
		"leaves no partial state behind a failed init");
	memzero(&ep,sizeof(ep));
	check(dwc_ep_init(&ep,NULL,"dwc-pcie-ep-unwind",dwc_dbi,sizeof(dwc_dbi),
		dwc_dbi2,0,dwc_atu,sizeof(dwc_atu),1,1)==EINVAL,
		"rejects an empty DBI2 window");
	check(dwc_ep_init(&ep,NULL,"dwc-pcie-ep-unwind",dwc_dbi,sizeof(dwc_dbi),
		dwc_dbi2,sizeof(dwc_dbi2),dwc_atu,sizeof(dwc_atu),1,1)==0,
		"initializes after a rejected window");
	check(dwc_ep_config_bar(&ep,0,0,0,0x1000,PCI_EPC_BAR_MEM)==0,
		"programs a BAR before registration");
	check(ep.epc.registered==false&&ep.epc.dev==NULL,
		"keeps the EPC unregistered and off the RC host path");
	dwc_ep_clear(&ep);
	#undef check
}

static int dwc_pcie_ep_selftest(void){
	unsigned passed=0,failed=0;
	dwc_init_cases(&passed,&failed);
	dwc_bar_cases(&passed,&failed);
	dwc_atu_cases(&passed,&failed);
	dwc_irq_cases(&passed,&failed);
	dwc_unwind_cases(&passed,&failed);
	log_info("dwc-pcie-ep self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(dwc_pcie_ep,"dwc-pcie-ep","DesignWare PCIe endpoint backend",dwc_pcie_ep_selftest,SELFTEST_ALLOW_ENODEV);
