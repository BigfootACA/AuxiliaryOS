/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Open Firmware PCI INTx routing
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/pci/pci.h>

static int node_cells(fdt fdt,int node,const char*name,int fallback){
	int len;
	const fdt32_t*p=fdt_getprop(fdt,node,name,&len);
	return p&&len==4?(int)fdt32_to_cpu(*p):fallback;
}

static bool child_match(
	const fdt32_t*entry,const uint32_t*child,const fdt32_t*mask,unsigned cells
){
	for(unsigned i=0;i<cells;i++){
		uint32_t m=mask?fdt32_to_cpu(mask[i]):0xffffffff;
		if((fdt32_to_cpu(entry[i])&m)!=(child[i]&m))return false;
	}
	return true;
}

static int gic_irq(const fdt32_t*spec,unsigned cells){
	uint32_t type,number;
	if(cells<2)return -1;
	type=fdt32_to_cpu(spec[0]),number=fdt32_to_cpu(spec[1]);
	if(type==0&&number<IRQ_COUNT-IRQ_SPI_BASE)return IRQ_SPI_BASE+number;
	if(type==1&&number<16)return IRQ_PPI_BASE+number;
	return -1;
}

int pci_of_map_irq(pci_dev*dev){
	pci_host_bridge*host;
	pci_dev*map;
	pci_bus*bus;
	fdt tree;
	uint8_t pin,line=0xff;
	uint32_t child[8]={0};
	const fdt32_t*imap,*mask;
	int len,mask_len,child_ac,child_ic,child_cells;
	if(unlikely(!dev||!dev->bus||!dev->bus->domain))return -1;
	if(pci_read_config_byte(dev,PCI_INTERRUPT_PIN,&pin)!=0||pin<1||pin>4)return -1;
	host=dev->bus->domain->host;
	map=dev,bus=dev->bus;
	while(bus->parent&&bus->self){
		pin=((pin-1+PCI_SLOT(map->devfn))&3)+1;
		map=bus->self,bus=bus->parent;
	}
	tree=host->of_fdt;
	if(!tree||host->of_node<0)goto fallback;
	child_ac=node_cells(tree,host->of_node,"#address-cells",3);
	child_ic=node_cells(tree,host->of_node,"#interrupt-cells",1);
	child_cells=child_ac+child_ic;
	if(child_ac<1||child_cells>(int)ARRAYLEN(child))goto fallback;
	child[0]=(uint32_t)map->devfn<<8;
	child[child_ac]=pin;
	imap=fdt_getprop(tree,host->of_node,"interrupt-map",&len);
	mask=fdt_getprop(tree,host->of_node,"interrupt-map-mask",&mask_len);
	if(!imap||len<=0)goto fallback;
	if(!mask||mask_len<child_cells*4)mask=NULL;
	while(len>=(child_cells+1)*4){
		uint32_t phandle;
		int parent,pac,pic,cells;
		const fdt32_t*parent_spec;
		phandle=fdt32_to_cpu(imap[child_cells]);
		if(of_find_node_offset_by_phandle(tree,phandle,&parent)!=0)break;
		pac=node_cells(tree,parent,"#address-cells",0);
		pic=node_cells(tree,parent,"#interrupt-cells",0);
		cells=child_cells+1+pac+pic;
		if(cells<=child_cells+1||len<cells*4)break;
		parent_spec=imap+child_cells+1+pac;
		if(child_match(imap,child,mask,child_cells)){
			irq_fwspec spec={.fdt=tree,.node=parent};
			unsigned irq;
			if(pic>0&&pic<=(int)IRQ_FWSPEC_CELLS){
				spec.param_count=(unsigned)pic;
				for(int i=0;i<pic;i++)
					spec.param[i]=fdt32_to_cpu(parent_spec[i]);
				if(irq_domain_resolve(&spec,&irq,NULL)==0)return (int)irq;
			}
			return gic_irq(parent_spec,pic);
		}
		imap+=cells,len-=cells*4;
	}
	fallback:
	if(pci_read_config_byte(dev,PCI_INTERRUPT_LINE,&line)==0&&line<IRQ_COUNT)
		return line;
	return -1;
}
