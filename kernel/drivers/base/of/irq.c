/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "of-private.h"
#include<kernel/core/of-tree.h>

int of_irq_get_parent(of_node*node,of_node*parent){
	const fdt32_t*extended;
	of_phandle_args args;
	of_node candidate,current;
	int len,r;
	uint32_t phandle;
	if(unlikely(!node||!parent||!of_node_is_valid(node)))return EINVAL;
	/* An interrupts-extended entry carries its own interrupt-parent. */
	extended=of_get_property(node,"interrupts-extended",&len);
	if(extended){
		r=of_parse_phandle_with_args(
			node,"interrupts-extended","#interrupt-cells",0,&args
		);
		if(r)return r;
		*parent=args.node;
		return 0;
	}
	if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	current=*node;
	for(unsigned depth=0;depth<64;depth++){
		/*
		 * Follow an explicit interrupt-parent when present, otherwise walk
		 * the physical parent chain.  The first ancestor carrying
		 * #interrupt-cells is the interrupt parent; this matters for buses
		 * such as SPMI whose controller is also an interrupt controller.
		 */
		if(of_get_property(&current,"interrupt-parent",&len)){
			if(len!=(int)sizeof(fdt32_t))return EINVAL;
			r=of_read_u32(&current,"interrupt-parent",&phandle);
			if(r<0||phandle==0)return EINVAL;
			if((r=of_find_node_by_phandle(node,phandle,&candidate))!=0)return r;
		}else{
			if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
			if(of_get_parent(&current,&candidate))return ENOENT;
		}
		if(of_get_property(&candidate,"#interrupt-cells",&len)){
			if(len!=(int)sizeof(fdt32_t))return EINVAL;
			*parent=candidate;
			return 0;
		}
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(of_node_equal(&candidate,&current))return ELOOP;
		current=candidate;
	}
	return ELOOP;
}

static int of_irq_get_spec(of_node*node,int index,irq_fwspec*spec){
	const fdt32_t*cell_prop;
	const fdt32_t*extended;
	of_node parent;
	of_phandle_args args;
	uint32_t cells;
	int count,len,r;
	if(unlikely(!spec||index<0||!of_node_is_valid(node)))return EINVAL;
	extended=of_get_property(node,"interrupts-extended",&len);
	if(extended){
		r=of_parse_phandle_with_args(
			node,"interrupts-extended","#interrupt-cells",index,&args
		);
		if(r!=0)return r;
		parent=args.node;
		cells=(uint32_t)args.args_count;
		if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
		for(len=0;len<(int)cells;len++)spec->param[len]=args.args[len];
	}else{
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		if((r=of_irq_get_parent(node,&parent)))return r;
		cell_prop=of_get_property(&parent,"#interrupt-cells",&len);
		if(unlikely(!cell_prop||len!=(int)sizeof(*cell_prop)))return EINVAL;
		cells=fdt32_to_cpu(*cell_prop);
		if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
		count=of_count_u32(node,"interrupts");
		if(count<0)return count==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
		if(count%(int)cells!=0)return EINVAL;
		if((size_t)index>=(size_t)count/cells)return ENOENT;
		for(len=0;len<(int)cells;len++){
			r=of_read_u32_index(
				node,"interrupts",index*(int)cells+len,&spec->param[len]
			);
			if(r<0)return EINVAL;
		}
	}
	spec->fdt=of_node_get_fdt(&parent),spec->node=of_node_legacy_offset(&parent),spec->param_count=cells;
	return 0;
}

int of_irq_get(of_node*node,int index,unsigned*irq,irq_type*type_out){
	irq_fwspec spec={0};
	int r;
	if(irq)*irq=IRQ_SPURIOUS;
	if(type_out)*type_out=IRQ_TYPE_NONE;
	if(unlikely(!irq))return EINVAL;
	if((r=of_irq_get_spec(node,index,&spec))!=0)return r;
	return irq_domain_resolve(&spec,irq,type_out);
}

int of_irq_get_affinity(of_node*node,int index,cpumask_t*mask){
	irq_fwspec spec={0};
	int r;
	if(unlikely(!mask))return EINVAL;
	if((r=of_irq_get_spec(node,index,&spec))!=0)return r;
	return irq_domain_get_affinity(&spec,mask);
}

static int of_irq_resolve_cells(
	of_node*parent,const fdt32_t*cells,uint32_t count,
	unsigned*irq,irq_type*type
){
	irq_fwspec spec={0};
	if(unlikely(!parent||!cells||!count||count>IRQ_FWSPEC_CELLS))return EINVAL;
	spec.fdt=of_node_get_fdt(parent);
	spec.node=of_node_legacy_offset(parent);
	spec.param_count=count;
	for(uint32_t index=0;index<count;index++)spec.param[index]=fdt32_to_cpu(cells[index]);
	return irq_domain_resolve(&spec,irq,type);
}

static int of_irq_get_standard(
	of_node*node,unsigned*irqs,irq_type*types,
	unsigned capacity,unsigned*count
){
	const fdt32_t*cell_prop,*list;
	of_node parent;
	uint32_t cells;
	unsigned entries,words;
	int len,r;
	if((r=of_irq_get_parent(node,&parent))!=0)return r;
	cell_prop=of_get_property(&parent,"#interrupt-cells",&len);
	if(unlikely(!cell_prop||len!=(int)sizeof(*cell_prop)))return EINVAL;
	cells=fdt32_to_cpu(*cell_prop);
	if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
	list=of_get_property(node,"interrupts",&len);
	if(!list)return len==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(len<=0||len%(int)sizeof(*list))return EINVAL;
	words=(unsigned)len/sizeof(*list);
	if(words%cells)return EINVAL;
	entries=words/cells;
	if(entries>capacity)return E2BIG;
	for(unsigned index=0;index<entries;index++){
		r=of_irq_resolve_cells(&parent,&list[index*cells],cells,&irqs[index],&types[index]);
		if(r)return r;
	}
	*count=entries;
	return 0;
}

static int of_irq_get_extended(
	of_node*node,const fdt32_t*list,int len,
	unsigned*irqs,irq_type*types,unsigned capacity,unsigned*count
){
	const fdt32_t*cell_prop;
	of_node parent={0};
	uint32_t cells=0,cached_phandle=0,phandle;
	unsigned entries=0,pos=0,words;
	int prop_len,r;
	if(len<=0||len%(int)sizeof(*list))return EINVAL;
	words=(unsigned)len/sizeof(*list);
	while(pos<words){
		phandle=fdt32_to_cpu(list[pos++]);
		if(!phandle)return EINVAL;
		if(phandle!=cached_phandle){
			if((r=of_find_node_by_phandle(node,phandle,&parent))!=0)return r;
			cell_prop=of_get_property(&parent,"#interrupt-cells",&prop_len);
			if(unlikely(!cell_prop||prop_len!=(int)sizeof(*cell_prop)))return EINVAL;
			cells=fdt32_to_cpu(*cell_prop);
			if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
			cached_phandle=phandle;
		}
		if(words-pos<cells)return EINVAL;
		if(entries>=capacity)return E2BIG;
		r=of_irq_resolve_cells(&parent,&list[pos],cells,&irqs[entries],&types[entries]);
		if(r)return r;
		pos+=cells;
		entries++;
	}
	if(!entries)return ENOENT;
	*count=entries;
	return 0;
}

int of_irq_get_array(of_node*node,unsigned*irqs,irq_type*types,unsigned capacity,unsigned*count){
	const fdt32_t*extended;
	int len;
	if(count)*count=0;
	if(unlikely(!irqs||!types||!capacity||!count||!of_node_is_valid(node)))return EINVAL;
	extended=of_get_property(node,"interrupts-extended",&len);
	if(extended)return of_irq_get_extended(node,extended,len,irqs,types,capacity,count);
	if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	return of_irq_get_standard(node,irqs,types,capacity,count);
}
