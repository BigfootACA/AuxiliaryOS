/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "of-private.h"

int of_irq_get_parent(of_node*node,of_node*parent){
	fdt tree;
	const fdt32_t*extended;
	of_phandle_args args;
	int candidate,current,len,r;
	uint32_t phandle;
	if(unlikely(!node||!parent||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(unlikely(fdt_check_header(tree)!=0||!fdt_get_name(tree,node->node,NULL)))
		return EINVAL;
	/* An interrupts-extended entry carries its own interrupt-parent. */
	extended=fdt_getprop(tree,node->node,"interrupts-extended",&len);
	if(extended){
		r=of_parse_phandle_with_args(
			node,"interrupts-extended","#interrupt-cells",0,&args
		);
		if(r)return r;
		*parent=args.node;
		return 0;
	}
	if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	current=node->node;
	for(unsigned depth=0;current>=0&&depth<64;depth++){
		/*
		 * Follow an explicit interrupt-parent when present, otherwise walk
		 * the physical parent chain.  The first ancestor carrying
		 * #interrupt-cells is the interrupt parent; this matters for buses
		 * such as SPMI whose controller is also an interrupt controller.
		 */
		if(fdt_getprop(tree,current,"interrupt-parent",&len)){
			if(len!=(int)sizeof(fdt32_t))return EINVAL;
			r=fdt_getprop_u32(tree,current,"interrupt-parent",0,&phandle);
			if(r<0||phandle==0)return EINVAL;
			if((r=of_find_node_by_phandle(node,phandle,parent))!=0)return r;
			candidate=parent->node;
		}else{
			if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
			candidate=fdt_parent_offset(tree,current);
			if(candidate<0)return ENOENT;
		}
		if(fdt_getprop(tree,candidate,"#interrupt-cells",&len)){
			if(len!=(int)sizeof(fdt32_t))return EINVAL;
			*parent=(of_node){.fdt=node->fdt,.node=candidate};
			return 0;
		}
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		if(candidate==current)return ELOOP;
		current=candidate;
	}
	return current<0?ENOENT:ELOOP;
}

int of_irq_get(of_node*node,int index,unsigned*irq,irq_type*type_out){
	const fdt32_t*cell_prop;
	const fdt32_t*extended;
	fdt tree;
	of_node parent;
	of_phandle_args args;
	irq_fwspec spec={0};
	uint32_t cells;
	int count,len,r;
	if(irq)*irq=IRQ_SPURIOUS;
	if(type_out)*type_out=IRQ_TYPE_NONE;
	if(unlikely(!node||!irq||index<0||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(unlikely(fdt_check_header(tree)!=0||!fdt_get_name(tree,node->node,NULL)))return EINVAL;
	extended=fdt_getprop(tree,node->node,"interrupts-extended",&len);
	if(extended){
		r=of_parse_phandle_with_args(
			node,"interrupts-extended","#interrupt-cells",index,&args
		);
		if(r!=0)return r;
		parent=args.node;
		cells=(uint32_t)args.args_count;
		if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
		for(len=0;len<(int)cells;len++)spec.param[len]=args.args[len];
	}else{
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		if((r=of_irq_get_parent(node,&parent)))return r;
		cell_prop=fdt_getprop(tree,parent.node,"#interrupt-cells",&len);
		if(unlikely(!cell_prop||len!=(int)sizeof(*cell_prop)))return EINVAL;
		cells=fdt32_to_cpu(*cell_prop);
		if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
		count=of_count_u32(node,"interrupts");
		if(count<0)return count==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
		if(count%(int)cells!=0)return EINVAL;
		if((size_t)index>=(size_t)count/cells)return ENOENT;
		for(len=0;len<(int)cells;len++){
			r=of_read_u32_index(
				node,"interrupts",index*(int)cells+len,&spec.param[len]
			);
			if(r<0)return EINVAL;
		}
	}
	spec.fdt=tree,spec.node=parent.node,spec.param_count=cells;
	return irq_domain_resolve(&spec,irq,type_out);
}

static int of_irq_resolve_cells(
	fdt tree,const of_node*parent,const fdt32_t*cells,uint32_t count,
	unsigned*irq,irq_type*type
){
	irq_fwspec spec={0};
	if(unlikely(!tree||!parent||!cells||!count||count>IRQ_FWSPEC_CELLS))return EINVAL;
	spec.fdt=tree;
	spec.node=parent->node;
	spec.param_count=count;
	for(uint32_t index=0;index<count;index++)spec.param[index]=fdt32_to_cpu(cells[index]);
	return irq_domain_resolve(&spec,irq,type);
}

static int of_irq_get_standard(
	of_node*node,fdt tree,unsigned*irqs,irq_type*types,
	unsigned capacity,unsigned*count
){
	const fdt32_t*cell_prop,*list;
	of_node parent;
	uint32_t cells;
	unsigned entries,words;
	int len,r;
	if((r=of_irq_get_parent(node,&parent))!=0)return r;
	cell_prop=fdt_getprop(tree,parent.node,"#interrupt-cells",&len);
	if(unlikely(!cell_prop||len!=(int)sizeof(*cell_prop)))return EINVAL;
	cells=fdt32_to_cpu(*cell_prop);
	if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
	list=fdt_getprop(tree,node->node,"interrupts",&len);
	if(!list)return len==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(len<=0||len%(int)sizeof(*list))return EINVAL;
	words=(unsigned)len/sizeof(*list);
	if(words%cells)return EINVAL;
	entries=words/cells;
	if(entries>capacity)return E2BIG;
	for(unsigned index=0;index<entries;index++){
		r=of_irq_resolve_cells(tree,&parent,&list[index*cells],cells,&irqs[index],&types[index]);
		if(r)return r;
	}
	*count=entries;
	return 0;
}

static int of_irq_get_extended(
	of_node*node,fdt tree,const fdt32_t*list,int len,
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
			cell_prop=fdt_getprop(tree,parent.node,"#interrupt-cells",&prop_len);
			if(unlikely(!cell_prop||prop_len!=(int)sizeof(*cell_prop)))return EINVAL;
			cells=fdt32_to_cpu(*cell_prop);
			if(!cells||cells>IRQ_FWSPEC_CELLS)return ENOTSUP;
			cached_phandle=phandle;
		}
		if(words-pos<cells)return EINVAL;
		if(entries>=capacity)return E2BIG;
		r=of_irq_resolve_cells(tree,&parent,&list[pos],cells,&irqs[entries],&types[entries]);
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
	fdt tree;
	int len;
	if(count)*count=0;
	if(unlikely(!node||!irqs||!types||!capacity||!count||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(unlikely(fdt_check_header(tree)!=0||!fdt_get_name(tree,node->node,NULL)))return EINVAL;
	extended=fdt_getprop(tree,node->node,"interrupts-extended",&len);
	if(extended)return of_irq_get_extended(node,tree,extended,len,irqs,types,capacity,count);
	if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
	return of_irq_get_standard(node,tree,irqs,types,capacity,count);
}
