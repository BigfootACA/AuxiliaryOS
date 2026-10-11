/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

int of_irq_parse_spec(of_node*node,int index,irq_fwspec*spec){
	if(!node||!spec||index<0)return EINVAL;
	fdt tree=of_node_get_fdt(node);
	if(!tree||fdt_check_header(tree)||!fdt_get_name(tree,node->node,NULL))return EINVAL;
	irq_fwspec result={.fdt=tree};
	of_node parent;
	int length,error;
	const fdt32_t*extended=fdt_getprop(tree,node->node,"interrupts-extended",&length);
	if(extended){
		of_phandle_args args;
		if((error=of_parse_phandle_with_args(node,"interrupts-extended","#interrupt-cells",index,&args)))return error;
		if(!args.args_count||args.args_count>IRQ_FWSPEC_CELLS)return ENOTSUP;
		parent=args.node;
		result.param_count=args.args_count;
		for(unsigned i=0;i<result.param_count;i++)result.param[i]=args.args[i];
	}else{
		if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
		if((error=of_irq_get_parent(node,&parent)))return error;
		const fdt32_t*cells=fdt_getprop(tree,parent.node,"#interrupt-cells",&length);
		if(!cells||length!=sizeof(*cells))return EINVAL;
		result.param_count=fdt32_to_cpu(*cells);
		if(!result.param_count||result.param_count>IRQ_FWSPEC_CELLS)return ENOTSUP;
		const fdt32_t*data=fdt_getprop(tree,node->node,"interrupts",&length);
		if(!data)return length==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
		if(length<=0||length%(result.param_count*sizeof(*data)))return EINVAL;
		size_t count=length/(result.param_count*sizeof(*data));
		if((size_t)index>=count)return ENOENT;
		for(unsigned i=0;i<result.param_count;i++)result.param[i]=fdt32_to_cpu(data[index*result.param_count+i]);
	}
	result.node=parent.node;
	*spec=result;
	return 0;
}

int acpi_driver_gsi(of_node*node,int index,uint32_t*gsi,irq_type*type){
	if(!gsi||!type)return EINVAL;
	irq_fwspec spec;
	int error=of_irq_parse_spec(node,index,&spec);
	if(error)return error;
	irq_domain*domain=irq_get_primary_domain();
	if(!domain||domain->fdt!=spec.fdt||domain->node!=spec.node)return ENOTSUP;
	uint64_t hwirq;
	if((error=irq_domain_translate(domain,&spec,&hwirq,type)))return error;
	if(hwirq>UINT32_MAX)return EOVERFLOW;
	*gsi=hwirq;
	return 0;
}
