/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Open firmware base functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<errno.h>
#include<libfdt.h>
#include<readable.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/irq.h>

int32_t of_get_address_cells(of_node*node){
	if(unlikely(!of_node_get_fdt(node)))return -FDT_ERR_NOTFOUND;
	return fdt_get_address_cells(of_node_get_fdt(node),node->node);
}

int32_t of_get_size_cells(of_node*node){
	if(unlikely(!of_node_get_fdt(node)))return -FDT_ERR_NOTFOUND;
	return fdt_get_size_cells(of_node_get_fdt(node),node->node);
}

char*of_get_path(of_node*node,size_t*length){
	int r;
	char*ret;
	if(length)*length=0;
	if(unlikely(!of_node_get_fdt(node)))return NULL;
	if(unlikely(!(ret=zalloc(PAGE_SIZE*2))))return NULL;
	r=fdt_get_path(of_node_get_fdt(node),node->node,ret,PAGE_SIZE*2-1);
	if(likely(r>0)){
		if(length)*length=r;
		return ret;
	}
	free(ret);
	return NULL;
}

char*of_get_name(of_node*node,size_t*length){
	char*ret;
	int len=0;
	const char*str;
	if(length)*length=0;
	if(unlikely(!of_node_get_fdt(node)))return NULL;
	str=fdt_get_name(of_node_get_fdt(node),node->node,&len);
	if(unlikely(!str||len<=0))return NULL;
	if(unlikely(!(ret=zalloc(len+1))))return NULL;
	if(length)*length=len;
	memcpy(ret,str,len);
	return ret;
}

char*of_read_string_index(of_node*node,const char*name,int id,size_t*length){
	char*ret;
	int len=0;
	const char*str;
	if(length)*length=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return NULL;
	str=fdt_stringlist_get(of_node_get_fdt(node),node->node,name,id,&len);
	if(unlikely(!str||len<=0))return NULL;
	if(unlikely(!(ret=zalloc(len+1))))return NULL;
	if(length)*length=len;
	memcpy(ret,str,len);
	return ret;
}

int of_read_u8_index(of_node*node,const char*name,int id,uint8_t*val){
	if(val)*val=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_getprop_u8(of_node_get_fdt(node),node->node,name,id,val);
}

int of_read_u16_index(of_node*node,const char*name,int id,uint16_t*val){
	if(val)*val=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_getprop_u16(of_node_get_fdt(node),node->node,name,id,val);
}

int of_read_u32_index(of_node*node,const char*name,int id,uint32_t*val){
	if(val)*val=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_getprop_u32(of_node_get_fdt(node),node->node,name,id,val);
}

int of_read_u64_index(of_node*node,const char*name,int id,uint64_t*val){
	if(val)*val=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_getprop_u64(of_node_get_fdt(node),node->node,name,id,val);
}

int of_read_un_index(of_node*node,const char*name,int id,uintn_t*val){
	if(val)*val=0;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_getprop_un(of_node_get_fdt(node),node->node,name,id,val);
}

int of_read_u8(of_node*node,const char*name,uint8_t*val){
	return of_read_u8_index(node,name,0,val);
}

int of_read_u16(of_node*node,const char*name,uint16_t*val){
	return of_read_u16_index(node,name,0,val);
}

int of_read_u32(of_node*node,const char*name,uint32_t*val){
	return of_read_u32_index(node,name,0,val);
}

int of_read_u64(of_node*node,const char*name,uint64_t*val){
	return of_read_u64_index(node,name,0,val);
}

int of_read_un(of_node*node,const char*name,uintn_t*val){
	return of_read_un_index(node,name,0,val);
}

char*of_read_string(of_node*node,const char*name,size_t*length){
	return of_read_string_index(node,name,0,length);
}

int of_count_u8(of_node*node,const char*name){
	int len;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	fdt_getprop(of_node_get_fdt(node),node->node,name,&len);
	if(len<0)return len;
	if(unlikely(len%sizeof(uint8_t)!=0))return -FDT_ERR_BADVALUE;
	return len/sizeof(uint8_t);
}

int of_count_u16(of_node*node,const char*name){
	int len;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	fdt_getprop(of_node_get_fdt(node),node->node,name,&len);
	if(len<0)return len;
	if(unlikely(len%sizeof(uint16_t)!=0))return -FDT_ERR_BADVALUE;
	return len/sizeof(uint16_t);
}

int of_count_u32(of_node*node,const char*name){
	int len;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	fdt_getprop(of_node_get_fdt(node),node->node,name,&len);
	if(len<0)return len;
	if(unlikely(len%sizeof(uint32_t)!=0))return -FDT_ERR_BADVALUE;
	return len/sizeof(uint32_t);
}

int of_count_u64(of_node*node,const char*name){
	int len;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	fdt_getprop(of_node_get_fdt(node),node->node,name,&len);
	if(len<0)return len;
	if(unlikely(len%sizeof(uint64_t)!=0))return -FDT_ERR_BADVALUE;
	return len/sizeof(uint64_t);
}

int of_count_un(of_node*node,const char*name){
	int len;
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	fdt_getprop(of_node_get_fdt(node),node->node,name,&len);
	if(len<0)return len;
	if(unlikely(len%sizeof(uintn_t)!=0))return -FDT_ERR_BADVALUE;
	return len/sizeof(uintn_t);
}

int of_count_string(of_node*node,const char*name){
	if(unlikely(!of_node_get_fdt(node)||!name))return -FDT_ERR_NOTFOUND;
	return fdt_stringlist_count(of_node_get_fdt(node),node->node,name);
}

bool of_get_reg(of_node*node,int index,uint64_t*base,uint64_t*size){
	if(unlikely(!of_node_get_fdt(node)))return false;
	return fdt_get_reg(of_node_get_fdt(node),node->node,index,base,size);
}

bool of_get_ranges(of_node*node,int index,uint64_t*base,uint64_t*target,uint64_t*size){
	if(unlikely(!of_node_get_fdt(node)))return false;
	return fdt_get_ranges(of_node_get_fdt(node),node->node,index,base,target,size);
}

bool of_is_enabled(of_node*node){
	if(unlikely(!of_node_get_fdt(node)))return false;
	return fdt_is_enabled(of_node_get_fdt(node),node->node);
}

bool of_is_compatible(of_node*node,const char*compatible){
	if(unlikely(!of_node_get_fdt(node)||!compatible))return false;
	return fdt_node_check_compatible(of_node_get_fdt(node),node->node,compatible);
}

bool of_is_child_enabled(of_node*node,const char*child){
	int r;
	char path[2048];
	if(unlikely(!of_node_get_fdt(node)))return false;
	memzero(path,sizeof(path));
	r=fdt_get_path(of_node_get_fdt(node),node->node,path,sizeof(path)-1);
	if(unlikely(r<0))return r;
	if(child)strlcat(path,child,sizeof(path)-1);
	r=fdt_path_offset(of_node_get_fdt(node),path);
	if(unlikely(r<0))return false;
	return fdt_is_enabled(of_node_get_fdt(node),r);
}

bool of_is_child_compatible(of_node*node,const char*child,const char*compatible){
	int r;
	char path[2048];
	if(unlikely(!of_node_get_fdt(node)||!compatible))return false;
	memzero(path,sizeof(path));
	r=fdt_get_path(of_node_get_fdt(node),node->node,path,sizeof(path)-1);
	if(unlikely(r<0))return r;
	if(child)strlcat(path,child,sizeof(path)-1);
	r=fdt_path_offset(of_node_get_fdt(node),path);
	if(unlikely(r<0))return false;
	return fdt_node_check_compatible(of_node_get_fdt(node),r,compatible);
}

fdt*of_node_get_fdt(of_node*node){
	return likely(node&&node->fdt)?*node->fdt:NULL;
}

int of_find_node_by_phandle(of_node*from,uint32_t phandle,of_node*out){
	fdt*holder;
	fdt tree;
	int node;
	if(unlikely(!from||!out||phandle==0))return EINVAL;
	if(unlikely(!(holder=from->fdt)||(tree=*holder)==NULL))return ENODEV;
	node=fdt_node_offset_by_phandle(tree,phandle);
	if(node<0)return ENOENT;
	memzero(out,sizeof(*out));
	out->fdt=holder;
	out->node=node;
	return 0;
}

static int phandle_cells(of_node*from,uint32_t phandle,const char*cells_name,of_node*provider){
	uint32_t cells;
	int r;
	if(unlikely(!cells_name))return EINVAL;
	if((r=of_find_node_by_phandle(from,phandle,provider)))return r;
	r=of_read_u32(provider,cells_name,&cells);
	if(r<0)return EINVAL;
	if(cells>OF_MAX_PHANDLE_ARGS)return E2BIG;
	return (int)cells;
}

static int parse_phandle(of_node*node,const char*list_name,const char*cells_name,int fixed_cells,int index,of_phandle_args*out,bool count_only){
	const fdt32_t*list;
	of_node provider;
	fdt tree;
	int len,pos=0,current=0,cells,r;
	uint32_t phandle;
	if(unlikely(!node||!list_name||index<0))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(node))))return ENODEV;
	list=fdt_getprop(tree,node->node,list_name,&len);
	if(!list)return len<0?ENOENT:EINVAL;
	if(len<0||len%(int)sizeof(*list))return EINVAL;
	len/=(int)sizeof(*list);
	while(pos<len){
		phandle=fdt32_to_cpu(list[pos++]);
		if(phandle==0)return EINVAL;
		if(fixed_cells>=0){
			cells=fixed_cells;
			if(cells>OF_MAX_PHANDLE_ARGS)return E2BIG;
			r=of_find_node_by_phandle(node,phandle,&provider);
			if(r)return r;
		}else{
			cells=phandle_cells(node,phandle,cells_name,&provider);
			if(cells<0)return cells;
		}
		if(cells>len-pos)return EINVAL;
		if(current==index){
			if(count_only)return 0;
			if(unlikely(!out))return EINVAL;
			memzero(out,sizeof(*out));
			out->node=provider;
			out->args_count=cells;
			for(r=0;r<cells;r++)out->args[r]=fdt32_to_cpu(list[pos+r]);
			return 0;
		}
		pos+=cells;
		current++;
	}
	return count_only?current:ENOENT;
}

int of_count_phandle_with_args(of_node*node,const char*list_name,const char*cells_name){
	return parse_phandle(node,list_name,cells_name,-1,INT_MAX,NULL,true);
}

int of_parse_phandle_with_args(of_node*node,const char*list_name,const char*cells_name,int index,of_phandle_args*out){
	return parse_phandle(node,list_name,cells_name,-1,index,out,false);
}

int of_parse_phandle_with_fixed_args(of_node*node,const char*list_name,int cells_count,int index,of_phandle_args*out){
	if(cells_count<0)return EINVAL;
	return parse_phandle(node,list_name,NULL,cells_count,index,out,false);
}

int of_parse_phandle_with_args_by_name(of_node*node,const char*list_name,const char*cells_name,const char*names_name,const char*name,of_phandle_args*out){
	fdt tree;
	int index;
	if(unlikely(!node||!names_name||!name))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(node))))return ENODEV;
	index=fdt_stringlist_search(tree,node->node,names_name,name);
	if(index<0)return ENOENT;
	return of_parse_phandle_with_args(node,list_name,cells_name,index,out);
}

int of_irq_get_parent(of_node*node,of_node*parent){
	fdt tree;
	const fdt32_t*extended;
	of_phandle_args args;
	int current,len,r;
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
	while(current>=0){
		/*
		 * Check the exact property length before loading its cell. In
		 * particular, never pass a missing or malformed property pointer to
		 * fdt32_to_cpu()/fdt32_ld().
		 */
		if(fdt_getprop(tree,current,"interrupt-parent",&len)){
			if(len!=(int)sizeof(fdt32_t))return EINVAL;
			r=fdt_getprop_u32(tree,current,"interrupt-parent",0,&phandle);
			if(r<0||phandle==0)return EINVAL;
			return of_find_node_by_phandle(node,phandle,parent);
		}
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		current=fdt_parent_offset(tree,current);
	}
	return ENOENT;
}

int of_irq_get(of_node*node,int index,unsigned*irq,irq_type*type_out){
	const fdt32_t*cell_prop;
	const fdt32_t*extended;
	fdt tree;
	of_node parent;
	of_phandle_args args;
	uint32_t cells,spec[3];
	int count,len,r;
	if(irq)*irq=IRQ_SPURIOUS;
	if(type_out)*type_out=IRQ_TYPE_NONE;
	if(unlikely(!node||!irq||index<0||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	if(unlikely(fdt_check_header(tree)!=0||!fdt_get_name(tree,node->node,NULL)))return EINVAL;
	extended=fdt_getprop(tree,node->node,"interrupts-extended",&len);
	if(extended){
		if((r=of_parse_phandle_with_args(
			node,"interrupts-extended","#interrupt-cells",index,&args
		))!=0)return r;
		parent=args.node;
		cells=(uint32_t)args.args_count;
		if(cells!=ARRAYLEN(spec))return ENOTSUP;
		for(len=0;len<(int)ARRAYLEN(spec);len++)spec[len]=args.args[len];
	}else{
		if(len!=-FDT_ERR_NOTFOUND)return EINVAL;
		if((r=of_irq_get_parent(node,&parent)))return r;
	cell_prop=fdt_getprop(tree,parent.node,"#interrupt-cells",&len);
	if(unlikely(!cell_prop||len!=(int)sizeof(*cell_prop)))return EINVAL;
	cells=fdt32_to_cpu(*cell_prop);
	if(cells!=ARRAYLEN(spec))return ENOTSUP;
	count=of_count_u32(node,"interrupts");
	if(count<0)return count==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	if(count%(int)cells!=0)return EINVAL;
	if((size_t)index>=(size_t)count/cells)return ENOENT;
	/*
	 * Use the checked scalar reader rather than retaining a raw property
	 * pointer. This keeps every fdt32 load behind property and index bounds.
	 */
	for(len=0;len<(int)ARRAYLEN(spec);len++){
		r=of_read_u32_index(node,"interrupts",index*(int)cells+len,&spec[len]);
		if(r<0)return EINVAL;
	}
	}
	if(spec[0]==0&&spec[1]<IRQ_COUNT-IRQ_SPI_BASE)*irq=IRQ_SPI_BASE+spec[1];
	else if(spec[0]==1&&spec[1]<16)*irq=IRQ_PPI_BASE+spec[1];
	else return EINVAL;
	/*
	 * The low nibble is the binding's trigger type. Bits above it are PPI
	 * affinity data, so ignore them only for a PPI; they are reserved for an
	 * SPI and accepting them would silently accept a malformed specifier.
	 */
	if(spec[0]==0&&spec[2]&~0xfU)return EINVAL;
	spec[2]&=0xf;
	if(spec[2]!=IRQ_TYPE_EDGE_RISING&&spec[2]!=IRQ_TYPE_EDGE_FALLING&&
	   spec[2]!=IRQ_TYPE_EDGE_BOTH&&spec[2]!=IRQ_TYPE_LEVEL_HIGH&&
	   spec[2]!=IRQ_TYPE_LEVEL_LOW)return EINVAL;
	if(type_out)*type_out=(irq_type)spec[2];
	return 0;
}
