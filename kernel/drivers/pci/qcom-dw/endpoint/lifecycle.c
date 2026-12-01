/* SPDX-License-Identifier: GPL-2.0 */
/* SM8450 PCIe endpoint probe and teardown, independent of the RC driver. */
#include"../qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-ep"
#include<errno.h>
#include<string.h>
#include"qcom-pcie-ep.h"

static const char*const qcom_pcie_ep_irq_names[QCOM_PCIE_EP_MAX_IRQS]={
	[QCOM_PCIE_EP_IRQ_GLOBAL]="global",
	[QCOM_PCIE_EP_IRQ_PERST]="perst",
	[QCOM_PCIE_EP_IRQ_DOORBELL]="doorbell",
	[QCOM_PCIE_EP_IRQ_DMA]="dma",
};

void qcom_pcie_ep_perst(qcom_pcie_ep*ep,bool asserted){
	if(!ep)return;
	ep->perst_asserted=asserted;
	ep->perst_events++;
	dwc_ep_link_up(&ep->dwc,!asserted);
	ep->link_up=!asserted;
	dev_debug(ep->dev,"PERST %s",asserted?"asserted":"deasserted");
}

static bool qcom_pcie_ep_irq(unsigned irq,void*arg){
	qcom_pcie_ep*ep=arg;
	if(!ep)return false;
	if(irq==ep->irqs[QCOM_PCIE_EP_IRQ_PERST])qcom_pcie_ep_perst(ep,!ep->perst_asserted);
	else{
		ep->link_events++;
		dwc_ep_link_up(&ep->dwc,true);
		ep->link_up=true;
	}
	return true;
}

static int qcom_pcie_ep_irq_lookup(qcom_pcie_ep*ep,unsigned index,unsigned*irq,irq_type*type){
	fdt tree=of_node_get_fdt(&ep->dev->of);
	int at;
	if(!tree)return ENOENT;
	at=fdt_stringlist_search(tree,ep->dev->of.node,"interrupt-names",
		qcom_pcie_ep_irq_names[index]);
	if(at<0)return ENOENT;
	return of_irq_get(&ep->dev->of,at,irq,type);
}

static const char*const qcom_pcie_ep_map_names[QCOM_PCIE_EP_REGS]={
	[QCOM_PCIE_EP_PARF]="parf",[QCOM_PCIE_EP_DBI]="dbi",
	[QCOM_PCIE_EP_ELBI]="elbi",[QCOM_PCIE_EP_ATU]="atu",
	[QCOM_PCIE_EP_ADDR_SPACE]="addr_space",[QCOM_PCIE_EP_MMIO]="mmio",
	[QCOM_PCIE_EP_DMA]="dma",
};

static bool qcom_pcie_ep_reg_required(unsigned index){
	return index==QCOM_PCIE_EP_PARF||index==QCOM_PCIE_EP_DBI||
		index==QCOM_PCIE_EP_ATU||index==QCOM_PCIE_EP_ADDR_SPACE;
}

static int qcom_pcie_ep_map(qcom_pcie_ep*ep){
	for(unsigned i=0;i<QCOM_PCIE_EP_REGS;i++){
		device_mem*res=qcom_pcie_named_resource(ep->dev,qcom_pcie_ep_map_names[i]);
		if(!res||!res->base||res->length>SIZE_MAX){
			if(qcom_pcie_ep_reg_required(i))return ENODEV;
			ep->regs[i]=NULL;
			ep->sizes[i]=0;
			continue;
		}
		ep->regs[i]=(void*)(uintptr_t)res->base;
		ep->sizes[i]=(size_t)res->length;
	}
	return 0;
}

static int qcom_pcie_ep_get_resources(qcom_pcie_ep*ep){
	int r;
	for(unsigned i=0;i<ep->clock_count;i++){
		ep->clocks[i]=clk_get_index(ep->dev,i);
		if(!ep->clocks[i])return EPROBE_DEFER;
		ep->clocks_resolved=i+1U;
	}
	ep->core_reset=reset_control_get(ep->dev,"core");
	if(!ep->core_reset)return EPROBE_DEFER;
	ep->lane=phy_get(ep->dev,"pciephy");
	if(!ep->lane)return EPROBE_DEFER;
	for(unsigned i=0;i<QCOM_PCIE_EP_MAX_IRQS;i++){
		unsigned irq;
		irq_type type;
		if(!ep->irq_present[i])continue;
		r=qcom_pcie_ep_irq_lookup(ep,i,&irq,&type);
		if(r!=0){
			if(i==QCOM_PCIE_EP_IRQ_GLOBAL)return r;
			continue;
		}
		if((r=irq_register(irq,qcom_pcie_ep_irq,ep,"qcom-pcie-ep"))!=0)return r;
		ep->irqs[i]=irq;
	}
	return 0;
}

void qcom_pcie_ep_release_resources(qcom_pcie_ep*ep){
	if(!ep)return;
	if(ep->registered&&!pci_epc_unregister(&ep->dwc.epc))
		ep->registered=false;
	for(unsigned i=0;i<QCOM_PCIE_EP_MAX_IRQS;i++)
		if(ep->irqs[i]){
			irq_unregister(ep->irqs[i]);
			ep->irqs[i]=0;
		}
	if(ep->lane){
		if(ep->lane_initialized||phy_cleanup_pending(ep->lane,PHY_CLEANUP_INIT))
			phy_exit(ep->lane);
		phy_put(ep->lane);
		ep->lane=NULL;
	}
	ep->lane_initialized=false;
	if(ep->core_reset){
		reset_control_put(ep->core_reset);
		ep->core_reset=NULL;
	}
	for(unsigned i=0;i<ep->clocks_resolved;i++){
		clk_put(ep->clocks[i]);
		ep->clocks[i]=NULL;
	}
	ep->clocks_resolved=0;
	if(!ep->registered)memzero(&ep->dwc,sizeof(ep->dwc));
	ep->link_up=false;
}

int qcom_pcie_ep_probe(device*dev){
	qcom_pcie_ep*ep;
	int r;
	if(!dev||!dev->data)return EINVAL;
	ep=dev->data;
	memzero(ep,sizeof(*ep));
	ep->dev=dev;
	if((r=qcom_pcie_ep_describe(of_node_get_fdt(&dev->of),dev->of.node,ep))!=0){
		dev_err(dev,"PCIe endpoint device tree: %s (%d)",strerror(r),r);
		return r;
	}
	ep->dev=dev;
	if((r=qcom_pcie_ep_roles(ep))!=0){
		dev_err(dev,"PCIe endpoint refuses a role conflict: %s (%d)",strerror(r),r);
		return r;
	}
	if((r=qcom_pcie_ep_map(ep))!=0){
		dev_err(dev,"PCIe endpoint regions are incomplete: %s (%d)",strerror(r),r);
		return r;
	}
	if((r=qcom_pcie_ep_get_resources(ep))!=0){
		dev_dbg(dev,"PCIe endpoint resources not ready: %s (%d)",strerror(r),r);
		qcom_pcie_ep_release_resources(ep);
		return r;
	}
	if((r=phy_init(ep->lane))!=0){
		dev_err(dev,"PCIe endpoint PHY initialization: %s (%d)",strerror(r),r);
		qcom_pcie_ep_release_resources(ep);
		return r;
	}
	ep->lane_initialized=true;
	if((r=dwc_ep_init(&ep->dwc,dev,"qcom-sm8450-pcie-ep",
		ep->regs[QCOM_PCIE_EP_DBI],ep->sizes[QCOM_PCIE_EP_DBI],
		ep->regs[QCOM_PCIE_EP_DBI],ep->sizes[QCOM_PCIE_EP_DBI],
		ep->regs[QCOM_PCIE_EP_ATU],ep->sizes[QCOM_PCIE_EP_ATU],1,4))!=0){
		qcom_pcie_ep_release_resources(ep);
		return r;
	}
	if((r=pci_epc_register(&ep->dwc.epc))!=0){
		qcom_pcie_ep_release_resources(ep);
		return r;
	}
	ep->registered=true;
	dev_info(dev,"Qualcomm SM8450 PCIe endpoint, x%u",ep->num_lanes);
	return 0;
}

int qcom_pcie_ep_remove(qcom_pcie_ep*ep){
	int r=0,first=0;
	if(!ep)return EINVAL;
	if(ep->registered&&(r=pci_epc_unregister(&ep->dwc.epc))!=0)first=r;
	else if(ep->registered)ep->registered=false;
	qcom_pcie_ep_release_resources(ep);
	return first;
}

#ifndef ACPI_DT_HOST
static const of_match qcom_pcie_ep_of_match[]={
	OF_MATCH("qcom,sm8450-pcie-ep",NULL),
	{NULL,NULL},
};

static int qcom_pcie_ep_device_probe(device*dev){
	return qcom_pcie_ep_probe(dev);
}

static int qcom_pcie_ep_device_remove(device*dev){
	return dev&&dev->data?qcom_pcie_ep_remove(dev->data):EINVAL;
}

static driver qcom_pcie_ep_driver={
	.id="qcom-pcie-ep",
	.name="Qualcomm SM8450 PCIe endpoint",
	.type=DRIVER_BUS,
	.data_size=sizeof(qcom_pcie_ep),
	.probe=qcom_pcie_ep_device_probe,
	.remove=qcom_pcie_ep_device_remove,
	.of=(of_match*)qcom_pcie_ep_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_pcie_ep_driver);
#endif
