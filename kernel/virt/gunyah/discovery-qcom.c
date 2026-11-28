/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gunyah-private.h"
#include<errno.h>
#include<libfdt.h>

static int read_reg(fdt tree,int node,uint64_t*tx,uint64_t*rx){
	int parent=fdt_parent_offset(tree,node),length;
	const fdt64_t*reg;
	if(parent<0||fdt_address_cells(tree,parent)!=2||fdt_size_cells(tree,parent)!=0)return EINVAL;
	reg=fdt_getprop(tree,node,"reg",&length);
	if(!reg||length!=16)return EPROTO;
	*tx=fdt64_to_cpu(reg[0]);*rx=fdt64_to_cpu(reg[1]);
	return *tx&&*rx&&*tx!=*rx&&*tx!=UINT64_MAX&&*rx!=UINT64_MAX?0:EPROTO;
}

static int read_irqs(fdt tree,int node,uint32_t*tx,uint32_t*rx,irq_type*tx_type,irq_type*rx_type){
	int parent=fdt_parent_offset(tree,node),length;
	const fdt32_t*irqs;
	int cells_length;
	if(parent<0)return EINVAL;
	const fdt32_t*cells=fdt_getprop(tree,parent,"#interrupt-cells",&cells_length);
	if(!cells||cells_length!=4||fdt32_to_cpu(*cells)!=3)return EINVAL;
	irqs=fdt_getprop(tree,node,"interrupts",&length);
	if(!irqs||length!=24)return EPROTO;
	if(fdt32_to_cpu(irqs[0])!=0||fdt32_to_cpu(irqs[3])!=0||
		fdt32_to_cpu(irqs[1])>=4096||fdt32_to_cpu(irqs[4])>=4096)return EPROTO;
	*tx=fdt32_to_cpu(irqs[1])+32;*rx=fdt32_to_cpu(irqs[4])+32;
	if(tx_type)*tx_type=(irq_type)fdt32_to_cpu(irqs[2]);
	if(rx_type)*rx_type=(irq_type)fdt32_to_cpu(irqs[5]);
	if(tx_type&&rx_type&&(!*tx_type||!*rx_type))return EPROTO;
	return *tx!=*rx?0:EPROTO;
}

int gh_rm_parse_boot_dtbo(const void*data,size_t size,gh_rm_endpoint*out){
	fdt tree=(fdt)data;
	int node=-1;
	gh_rm_endpoint endpoint={0};
	if(!data||!out||size<sizeof(struct fdt_header)||fdt_check_full(data,size))return EINVAL;
	while((node=fdt_node_offset_by_compatible(tree,node,"qcom,resource-manager"))>=0){
		int parent=fdt_parent_offset(tree,node);
		int status_length;
		const char*status=fdt_getprop(tree,node,"status",&status_length);
		if(status&&status_length>=8&&!strcmp(status,"disabled"))continue;
		if(parent<0)continue;
		if(endpoint.tx_cap)return EPROTO;
		if(read_reg(tree,node,&endpoint.tx_cap,&endpoint.rx_cap)||
			read_irqs(tree,node,&endpoint.tx_virq,&endpoint.rx_virq,
				&endpoint.tx_irq_type,&endpoint.rx_irq_type))return EPROTO;
		endpoint.source_tag=GH_RM_IO_SOURCE_BOOT_INFO;
		endpoint.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ;
	}
	if(node!=-FDT_ERR_NOTFOUND)return EPROTO;
	if(!endpoint.tx_cap)return ENODEV;
	*out=endpoint;
	return 0;
}
