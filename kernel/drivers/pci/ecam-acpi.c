/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-dt.h>
#ifndef ACPI_DT_HOST
#include"../base/acpi/description-private.h"
#include<kernel/pci/pci.h>
#include<kernel/soc/dma.h>

static int route_gsi(const pci_host_bridge*host,unsigned slot,unsigned pin,uint32_t*gsi){
	fdt tree=host->of_fdt;
	int length,mask_length;
	const fdt32_t*map=fdt_getprop(tree,host->of_node,"interrupt-map",&length);
	const fdt32_t*mask=fdt_getprop(tree,host->of_node,"interrupt-map-mask",&mask_length);
	if(!map)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(!mask||mask_length!=4*sizeof(*mask)||length%sizeof(*map))return ENOTSUP;
	uint32_t child[4]={slot<<11,0,0,pin+1};
	size_t remaining=length/sizeof(*map);
	while(remaining>=5){
		int parent=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(map[4]));
		if(parent<0)return EINVAL;
		uint32_t address_cells=0,irq_cells=0;
		(void)fdt_getprop_u32(tree,parent,"#address-cells",0,&address_cells);
		if(fdt_getprop_u32(tree,parent,"#interrupt-cells",0,&irq_cells)||!irq_cells||irq_cells>IRQ_FWSPEC_CELLS)return EINVAL;
		if(address_cells>2)return ENOTSUP;
		size_t words=5+address_cells+irq_cells;
		if(words>remaining)return EINVAL;
		bool match=true;
		for(unsigned i=0;i<4;i++)if((child[i]&fdt32_to_cpu(mask[i]))!=(fdt32_to_cpu(map[i])&fdt32_to_cpu(mask[i])))match=false;
		if(match){
			irq_domain*domain=irq_get_primary_domain();
			if(!domain||domain->fdt!=tree||domain->node!=parent)return ENOTSUP;
			irq_fwspec spec={.fdt=tree,.node=parent,.param_count=irq_cells};
			for(unsigned i=0;i<irq_cells;i++)spec.param[i]=fdt32_to_cpu(map[5+address_cells+i]);
			uint64_t number;
			irq_type type;
			int error=irq_domain_translate(domain,&spec,&number,&type);
			if(error)return error;
			if(number>UINT32_MAX||type!=IRQ_TYPE_LEVEL_HIGH)return ENOTSUP;
			*gsi=number;
			return 0;
		}
		map+=words;
		remaining-=words;
	}
	return remaining?EINVAL:ENOENT;
}

static int describe_ecam(device*dev,const acpi_description_context*context,acpi_description_builder*builder){
	(void)context;
	/* The generic ECAM driver embeds its public host bridge first. */
	pci_host_bridge*host=dev->data;
	if(!host||host->dev!=dev||host->cfg_size!=PCI_CFG_SPACE_EXP_SIZE)return ENOTSUP;
	acpi_object_description object={.kind=ACPI_OBJECT_PCI_ROOT};
	object.uid=((uint32_t)host->domain.number<<8)|host->bus_start;
	if(object.uid>0xfff)return ENOTSUP;
	if(!object.uid)memcpy(object.name,"PCI0",5);
	else snprintf(object.name,sizeof(object.name),"P%03X",object.uid);
	spinlock_lock(&dev->lock);
	if(dev->res){
		object.pci_root.ecam=dev->res->real;
		object.pci_root.size=dev->res->length;
	}
	spinlock_unlock(&dev->lock);
	object.pci_root.segment=host->domain.number;
	object.pci_root.first_bus=host->bus_start;
	object.pci_root.last_bus=host->bus_end;
	object.pci_root.coherent=dma_is_coherent(dev);
	acpi_object_token root;
	int error=acpi_description_add(builder,&object,&root);
	if(error)return error;
	for(unsigned i=0;i<host->window_count;i++){
		const struct pci_window*window=host->windows+i;
		object=(acpi_object_description){.kind=ACPI_OBJECT_PCI_WINDOW};
		object.pci_window.parent=root;
		object.pci_window.bus=window->bus_start;
		object.pci_window.cpu=window->cpu_start;
		object.pci_window.size=window->size;
		object.pci_window.type=window->flags&PCI_RESOURCE_IO?ACPI_PCI_IO:window->flags&PCI_RESOURCE_PREFETCH?ACPI_PCI_PREFETCH:ACPI_PCI_MEMORY;
		acpi_object_token token;
		if((error=acpi_description_add(builder,&object,&token)))return error;
	}
	for(unsigned slot=0;slot<32;slot++)for(unsigned pin=0;pin<4;pin++){
		object=(acpi_object_description){.kind=ACPI_OBJECT_PCI_ROUTE};
		object.pci_route.parent=root;
		object.pci_route.slot=slot;
		object.pci_route.pin=pin;
		error=route_gsi(host,slot,pin,&object.pci_route.gsi);
		if(error==ENOENT)continue;
		if(error)return error;
		acpi_object_token token;
		if((error=acpi_description_add(builder,&object,&token)))return error;
	}
	return 0;
}

#endif

#if defined(ACPI_DT_HOST)||defined(CONFIG_PCI_QCOM)
extern const driver_acpi_ops qcom_pcie_acpi;
#endif

const driver_acpi_ops pci_ecam_acpi={
	#ifndef ACPI_DT_HOST
	.describe=describe_ecam,
	#endif
#if defined(ACPI_DT_HOST)||defined(CONFIG_PCI_QCOM)
	.dt_next=&qcom_pcie_acpi,
#endif
};
