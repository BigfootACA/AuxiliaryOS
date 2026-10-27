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
#include <errno.h>
#include <string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include <kernel/core/driver.h>
#include<kernel/pci/pci.h>
#include "pci-internal.h"

void pci_of_clear_function(pci_dev *dev)
{
	dev->function_of_fdt = NULL;
	dev->function_of_node = -1;
	dev->function_of_state = PCI_FUNCTION_OF_ABSENT;
	dev->function_of_error = 0;
}

static int pci_of_child_devfn(fdt tree, int node, uint8_t *devfn)
{
	const fdt32_t *reg;
	uint32_t high;
	int length;

	reg = fdt_getprop(tree, node, "reg", &length);
	if (!reg)
		return length == -FDT_ERR_NOTFOUND ? ENOENT : EINVAL;
	if (length < 5 * sizeof(*reg) || length % (5 * sizeof(*reg)))
		return EINVAL;
	high = fdt32_to_cpu(reg[0]);
	if ((high & ~0x00ffff00U) || reg[1] || reg[2] || reg[3] || reg[4])
		return EINVAL;
	*devfn = (uint8_t)(high >> 8);
	return 0;
}

static int pci_of_available(fdt tree, int node, bool *available)
{
	const char *status;
	int length;

	*available = true;
	while (node >= 0) {
		status = fdt_getprop(tree, node, "status", &length);
		if (status) {
			if (length < 1 || status[length - 1] ||
			    memchr(status, 0, (size_t)length - 1))
				return EINVAL;
			if (strcmp(status, "ok") && strcmp(status, "okay"))
				*available = false;
		} else if (length != -FDT_ERR_NOTFOUND) {
			return EINVAL;
		}
		node = fdt_parent_offset(tree, node);
	}
	return node == -FDT_ERR_NOTFOUND ? 0 : EINVAL;
}

static int pci_of_find_function(fdt tree, int parent, uint8_t devfn,
				int *result, bool *available)
{
	int child, found = -1, r;
	uint8_t candidate;

	*result = -1;
	*available = false;
	child = fdt_first_subnode(tree, parent);
	while (child >= 0) {
		r = pci_of_child_devfn(tree, child, &candidate);
		if (r && r != ENOENT)
			return r;
		if (!r && candidate == devfn) {
			if (found >= 0)
				return EEXIST;
			found = child;
		}
		child = fdt_next_subnode(tree, child);
	}
	if (child != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (found < 0)
		return ENOENT;
	r = pci_of_available(tree, found, available);
	if (!r)
		*result = found;
	return r;
}

void pci_of_associate_function(pci_dev *dev)
{
	pci_host_bridge *host;
	pci_dev *bridge;
	fdt tree;
	bool available, parent_available = true;
	int parent, node, r = EINVAL;

	if (!dev)
		return;
	pci_of_clear_function(dev);
	if (!dev->bus || !dev->bus->domain || !dev->bus->domain->host)
		goto invalid;
	host = dev->bus->domain->host;
	tree = host->of_fdt;
	if (!tree)
		return;
	parent = host->of_node;
	if (parent < 0 || fdt_check_header(tree) || !fdt_get_name(tree, parent, NULL) ||
	    !dev->dev || of_node_get_fdt(&dev->dev->of) != tree ||
	    dev->dev->of.node != host->of_node)
		goto invalid;
	if (dev->bus->parent) {
		bridge = dev->bus->self;
		if (!bridge || bridge->bus != dev->bus->parent || bridge->removed)
			goto invalid;
		if (bridge->function_of_state == PCI_FUNCTION_OF_ABSENT)
			return;
		if (bridge->function_of_state == PCI_FUNCTION_OF_INVALID) {
			r = bridge->function_of_error ? bridge->function_of_error : EINVAL;
			goto invalid;
		}
		if ((bridge->function_of_state != PCI_FUNCTION_OF_AVAILABLE &&
		     bridge->function_of_state != PCI_FUNCTION_OF_UNAVAILABLE) ||
		    bridge->function_of_fdt != tree || bridge->function_of_node < 0)
			goto invalid;
		parent = bridge->function_of_node;
		parent_available = bridge->function_of_state == PCI_FUNCTION_OF_AVAILABLE;
	}
	r = pci_of_find_function(tree, parent, dev->devfn, &node, &available);
	if (r == ENOENT)
		return;
	if (r)
		goto invalid;
	dev->function_of_fdt = tree;
	dev->function_of_node = node;
	dev->function_of_state = available && parent_available ?
		PCI_FUNCTION_OF_AVAILABLE : PCI_FUNCTION_OF_UNAVAILABLE;
	return;
invalid:
	dev->function_of_state = PCI_FUNCTION_OF_INVALID;
	dev->function_of_error = r;
}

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
	if(pci_read_config_byte(dev,PCI_INTERRUPT_LINE,&line)==0&&
	   (unsigned)line<IRQ_COUNT)
		return line;
	return -1;
}

/* A disabled bridge node is a powered-off port; reads to it may never complete. */
bool pci_of_skip_config_read(pci_bus *bus, uint8_t devfn)
{
	pci_host_bridge *host;
	pci_dev *bridge;
	fdt tree;
	bool available;
	int parent, node;

	if (!bus || !bus->domain || !(host = bus->domain->host) || !(tree = host->of_fdt))
		return false;
	parent = host->of_node;
	if (bus->parent) {
		bridge = bus->self;
		if (!bridge || bridge->function_of_fdt != tree ||
		    (bridge->function_of_state != PCI_FUNCTION_OF_AVAILABLE &&
		     bridge->function_of_state != PCI_FUNCTION_OF_UNAVAILABLE))
			return false;
		parent = bridge->function_of_node;
	}
	if (parent < 0 || pci_of_find_function(tree, parent, devfn, &node, &available) || available)
		return false;
	return fdt_getprop(tree, node, "bus-range", NULL) &&
	       !strcmp(fdt_getprop(tree, node, "device_type", NULL) ?: "", "pci");
}
