/* SPDX-License-Identifier: GPL-2.0 */
/* SM8450 PCIe endpoint resources and role checks. */
#include<errno.h>
#include<kernel/core/of.h>
#include<string.h>
#include<kernel/core/log.h>
#include"qcom-pcie-ep.h"
#include"../qcom-dw-pcie.h"
#undef TAG
#define TAG "qcom-pcie-ep"

static const char*const qcom_pcie_ep_reg_names[QCOM_PCIE_EP_REGS]={
	[QCOM_PCIE_EP_PARF]="parf",
	[QCOM_PCIE_EP_DBI]="dbi",
	[QCOM_PCIE_EP_ELBI]="elbi",
	[QCOM_PCIE_EP_ATU]="atu",
	[QCOM_PCIE_EP_ADDR_SPACE]="addr_space",
	[QCOM_PCIE_EP_MMIO]="mmio",
	[QCOM_PCIE_EP_DMA]="dma",
};

static const char*const qcom_pcie_ep_irq_names[QCOM_PCIE_EP_MAX_IRQS]={
	[QCOM_PCIE_EP_IRQ_GLOBAL]="global",
	[QCOM_PCIE_EP_IRQ_PERST]="perst",
	[QCOM_PCIE_EP_IRQ_DOORBELL]="doorbell",
	[QCOM_PCIE_EP_IRQ_DMA]="dma",
};

static const char*const qcom_pcie_ep_clock_names[QCOM_PCIE_EP_MAX_CLOCKS]={
	"aux","cfg","bus_master","bus_slave","slave_q2a","ref","ddrss_sf_tbu","aggre_noc_axi",
};

int qcom_pcie_ep_describe(const void*tree_data,int node,qcom_pcie_ep*ep){
	fdt tree=(fdt)tree_data;
	const void*reg;
	const fdt32_t*cells;
	const fdt32_t*lanes;
	unsigned ac,sc,entry=16U;
	int parent,names,length,count;
	if(!ep)return EINVAL;
	memzero(ep,sizeof(*ep));
	if(!tree||node<0)return EINVAL;
	if(fdt_node_check_compatible(tree,node,"qcom,sm8450-pcie-ep"))return EINVAL;
	parent=of_parent_offset(tree,node);
	ac=fdt_get_address_cells(tree,parent);
	sc=fdt_get_size_cells(tree,parent);
	if(!ac||ac>2||!sc||sc>2)return EINVAL;
	entry=(ac+sc)*4U;
	names=fdt_stringlist_count(tree,node,"reg-names");
	reg=fdt_getprop(tree,node,"reg",&length);
	if(names<0||!reg||length<=0||(unsigned)length%entry)return ENODEV;
	for(unsigned i=0;i<QCOM_PCIE_EP_REGS;i++){
		int index=fdt_stringlist_search(tree,node,"reg-names",qcom_pcie_ep_reg_names[i]);
		if(index<0||index>=names)continue;
		if((unsigned)(index+1)*entry>(unsigned)length)return EFAULT;
		cells=(const fdt32_t*)reg+(index*(int)(entry/4U));
		if(entry!=16U)return EINVAL;
		ep->regs[i]=(void*)(uintptr_t)(((uint64_t)fdt32_to_cpu(cells[0])<<32)|
			fdt32_to_cpu(cells[1]));
		uint64_t size=((uint64_t)fdt32_to_cpu(cells[2])<<32)|fdt32_to_cpu(cells[3]);
		if(size>SIZE_MAX)return EOVERFLOW;
		ep->sizes[i]=(size_t)size;
		if(!ep->regs[i]||!ep->sizes[i])return EFAULT;
	}
	if(!ep->regs[QCOM_PCIE_EP_PARF]||!ep->regs[QCOM_PCIE_EP_DBI]||
	   !ep->regs[QCOM_PCIE_EP_ATU]||!ep->regs[QCOM_PCIE_EP_ADDR_SPACE])return ENODEV;
	count=fdt_stringlist_count(tree,node,"clock-names");
	if(count<0||(unsigned)count>QCOM_PCIE_EP_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		int name_length;
		const char*name=fdt_stringlist_get(tree,node,"clock-names",i,&name_length);
		bool known=false;
		if(!name||name_length<=0)return EINVAL;
		for(unsigned j=0;j<QCOM_PCIE_EP_MAX_CLOCKS;j++)
			if(!strcmp(name,qcom_pcie_ep_clock_names[j]))known=true;
		if(!known)return EINVAL;
	}
	ep->clock_count=(unsigned)count;
	count=fdt_stringlist_count(tree,node,"interrupt-names");
	if(count<0)return ENODEV;
	if((unsigned)count>QCOM_PCIE_EP_MAX_IRQS)return E2BIG;
	for(int i=0;i<count;i++){
		int name_length;
		const char*name=fdt_stringlist_get(tree,node,"interrupt-names",i,&name_length);
		bool known=false;
		if(!name||name_length<=0)return EINVAL;
		for(unsigned j=0;j<QCOM_PCIE_EP_MAX_IRQS;j++)
			if(!strcmp(name,qcom_pcie_ep_irq_names[j])){
				ep->irq_present[j]=true;
				known=true;
			}
		if(!known)return EINVAL;
	}
	if(!ep->irq_present[QCOM_PCIE_EP_IRQ_GLOBAL])return ENODEV;
	if(fdt_stringlist_search(tree,node,"reset-names","core")<0)return ENODEV;
	if(fdt_stringlist_search(tree,node,"phy-names","pciephy")<0)return ENODEV;
	lanes=fdt_getprop(tree,node,"num-lanes",&length);
	if(!lanes||length!=(int)sizeof(fdt32_t))return EINVAL;
	if(!fdt32_to_cpu(*lanes)||fdt32_to_cpu(*lanes)>16U)return ERANGE;
	ep->num_lanes=fdt32_to_cpu(*lanes);
	return 0;
}

static bool qcom_pcie_ep_is_rc(fdt tree,int node){
	const char*compatible=fdt_getprop(tree,node,"compatible",NULL);
	if(!compatible||fdt_node_check_compatible(tree,node,"qcom,sm8450-pcie-ep")==0)return false;
	for(const char*at=compatible;*at;at+=strlen(at)+1)
		if(!strncmp(at,"qcom,pcie",9))return true;
	return false;
}

static bool qcom_pcie_ep_overlap(uint64_t a,uint64_t asize,uint64_t b,uint64_t bsize){
	return a<b+bsize&&b<a+asize;
}

int qcom_pcie_ep_roles(qcom_pcie_ep*ep){
	fdt tree;
	int depth=0;
	if(!ep||!ep->dev)return EINVAL;
	tree=of_node_get_fdt(&ep->dev->of);
	if(!tree)return EINVAL;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		const void*reg;
		int parent,length;
		unsigned entry;
		if(node==ep->dev->of.node||!fdt_is_enabled(tree,node)||
		   !qcom_pcie_ep_is_rc(tree,node))continue;
		parent=of_parent_offset(tree,node);
		reg=fdt_getprop(tree,node,"reg",&length);
		entry=(fdt_get_address_cells(tree,parent)+fdt_get_size_cells(tree,parent))*4U;
		if(!reg||length<=0||!entry||(unsigned)length%entry)continue;
		for(int index=0;index+1<=(int)((unsigned)length/entry);index++){
			const fdt32_t*cells=(const fdt32_t*)reg+index*(entry/4U);
			uint64_t base;
			uint64_t size;
			if(entry!=16U)break;
			base=((uint64_t)fdt32_to_cpu(cells[0])<<32)|fdt32_to_cpu(cells[1]);
			size=((uint64_t)fdt32_to_cpu(cells[2])<<32)|fdt32_to_cpu(cells[3]);
			for(unsigned r=0;r<QCOM_PCIE_EP_REGS;r++)
				if(ep->regs[r]&&qcom_pcie_ep_overlap(base,size,
					(uint64_t)(uintptr_t)ep->regs[r],ep->sizes[r]))
					return EBUSY;
		}
	}
	return 0;
}
