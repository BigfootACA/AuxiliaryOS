/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Open firmware base functions
 *
 */

#include "of-private.h"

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
	if(likely(r>=0)){
		if(length)*length=strlen(ret);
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

static int of_translate_bus_address(fdt tree,int bus,uint64_t*address){
	uint64_t child,parent,length,delta;
	const void*ranges;
	int index,len;
	if(unlikely(!tree||bus<0||!address))return EINVAL;
	ranges=fdt_getprop(tree,bus,"ranges",&len);
	if(!ranges)return len==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	/* An empty ranges property is the OF representation of an identity map. */
	if(!len)return 0;
	if(len<0)return EINVAL;
	for(index=0;fdt_get_ranges(
		tree,bus,index,&child,&parent,&length
	);index++){
		if(!length||*address<child)continue;
		delta=*address-child;
		if(delta>=length)continue;
		if(parent>UINT64_MAX-delta)return EOVERFLOW;
		*address=parent+delta;
		return 0;
	}
	return index?ENOENT:EINVAL;
}

int of_translate_address(of_node*node,uint64_t*address){
	fdt tree;
	int bus,parent,r;
	unsigned depth;
	if(unlikely(!node||!address||(tree=of_node_get_fdt(node))==NULL))return EINVAL;
	bus=fdt_parent_offset(tree,node->node);
	for(depth=0;bus>=0&&depth<64U;depth++){
		parent=fdt_parent_offset(tree,bus);
		if(parent<0)break;
		if((r=of_translate_bus_address(tree,bus,address))!=0)return r;
		if(parent==bus)return ELOOP;
		bus=parent;
	}
	if(bus>=0&&depth==64U)return ELOOP;
	return 0;
}

int of_address_to_resource(
	of_node*node,int index,uint64_t*base,uint64_t*size
){
	fdt tree;
	uint64_t address=0,length=0;
	int r;
	if(base)*base=0;
	if(size)*size=0;
	if(unlikely(!node||index<0||(tree=of_node_get_fdt(node))==NULL))
		return EINVAL;
	if(!fdt_get_reg(tree,node->node,index,&address,&length))return ENOENT;
	if((r=of_translate_address(node,&address))!=0)return r;
	if(base)*base=address;
	if(size)*size=length;
	return 0;
}

bool of_read_bool(of_node*node,const char*name){
	if(unlikely(!of_node_get_fdt(node)||!name))return false;
	return fdt_getprop(of_node_get_fdt(node),node->node,name,NULL)!=NULL;
}

bool of_is_enabled(of_node*node){
	if(unlikely(!of_node_get_fdt(node)))return false;
	return fdt_is_enabled(of_node_get_fdt(node),node->node);
}

bool of_is_compatible(of_node*node,const char*compatible){
	if(unlikely(!of_node_get_fdt(node)||!compatible))return false;
	return fdt_node_check_compatible(
		of_node_get_fdt(node),node->node,compatible
	)==0;
}

bool of_is_child_enabled(of_node*node,const char*child){
	int r;
	char path[2048];
	if(unlikely(!of_node_get_fdt(node)))return false;
	memzero(path,sizeof(path));
	r=fdt_get_path(of_node_get_fdt(node),node->node,path,sizeof(path)-1);
	if(unlikely(r<0))return false;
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
	if(unlikely(r<0))return false;
	if(child)strlcat(path,child,sizeof(path)-1);
	r=fdt_path_offset(of_node_get_fdt(node),path);
	if(unlikely(r<0))return false;
	return fdt_node_check_compatible(of_node_get_fdt(node),r,compatible)==0;
}

fdt*of_node_get_fdt(of_node*node){
	return likely(node&&node->fdt)?*node->fdt:NULL;
}

static bool of_graph_name(fdt tree,int node,const char*prefix){
	const char*name=fdt_get_name(tree,node,NULL);
	size_t len;
	if(unlikely(!name||!prefix))return false;
	len=strlen(prefix);
	return strncmp(name,prefix,len)==0&&(name[len]==0||name[len]=='@');
}

static int of_graph_ports_node(of_node*parent){
	fdt tree;
	int node;
	if(unlikely(!parent||(tree=of_node_get_fdt(parent))==NULL))return -1;
	fdt_for_each_subnode(node,tree,parent->node)
		if(of_graph_name(tree,node,"ports"))return node;
	return parent->node;
}

static uint32_t of_graph_reg(fdt tree,int node){
	uint32_t value=0;
	if(fdt_getprop_u32(tree,node,"reg",0,&value)<0)value=0;
	return value;
}

int of_graph_get_port_by_id(of_node*parent,uint32_t id,of_node*out){
	fdt tree;
	int ports,node;
	if(unlikely(!parent||!out||(tree=of_node_get_fdt(parent))==NULL))return EINVAL;
	ports=of_graph_ports_node(parent);
	fdt_for_each_subnode(node,tree,ports){
		if(
			!of_graph_name(tree,node,"port")||
			of_graph_reg(tree,node)!=id
		)continue;
		out->fdt=parent->fdt;
		out->node=node;
		return 0;
	}
	return ENOENT;
}

int of_graph_get_endpoint_by_id(
	of_node*parent,uint32_t port_id,uint32_t endpoint_id,of_node*out
){
	of_node port;
	fdt tree;
	int node,r;
	if(unlikely(!out))return EINVAL;
	if((r=of_graph_get_port_by_id(parent,port_id,&port))!=0)return r;
	tree=of_node_get_fdt(&port);
	fdt_for_each_subnode(node,tree,port.node){
		if(
			!of_graph_name(tree,node,"endpoint")||
			of_graph_reg(tree,node)!=endpoint_id
		)continue;
		*out=(of_node){.fdt=parent->fdt,.node=node};
		return 0;
	}
	return ENOENT;
}

int of_graph_get_remote_endpoint(of_node*endpoint,of_node*out){
	uint32_t phandle;
	int r;
	if(unlikely(!endpoint||!out))return EINVAL;
	if((r=of_read_u32(endpoint,"remote-endpoint",&phandle))<0)return ENOENT;
	return of_find_node_by_phandle(endpoint,phandle,out);
}

int of_graph_get_remote_port_parent(of_node*endpoint,of_node*out){
	of_node remote;
	fdt tree;
	int parent,grandparent;
	if(unlikely(!out))return EINVAL;
	CHKRET(of_graph_get_remote_endpoint(endpoint,&remote));
	tree=of_node_get_fdt(&remote);
	parent=fdt_parent_offset(tree,remote.node);
	if(parent<0||!of_graph_name(tree,parent,"port"))return ENOENT;
	grandparent=fdt_parent_offset(tree,parent);
	if(grandparent>=0&&of_graph_name(tree,grandparent,"ports"))
		parent=fdt_parent_offset(tree,grandparent);
	else parent=grandparent;
	if(parent<0)return ENOENT;
	*out=(of_node){.fdt=endpoint->fdt,.node=parent};
	return 0;
}

int of_graph_get_next_endpoint(
	of_node*parent,const of_node*previous,of_node*out
){
	fdt tree;
	int ports,port,endpoint;
	bool return_next=previous==NULL;
	if(unlikely(!parent||!out||(tree=of_node_get_fdt(parent))==NULL))return EINVAL;
	ports=of_graph_ports_node(parent);
	fdt_for_each_subnode(port,tree,ports){
		if(!of_graph_name(tree,port,"port"))continue;
		fdt_for_each_subnode(endpoint,tree,port){
			if(!of_graph_name(tree,endpoint,"endpoint"))continue;
			if(return_next){
				*out=(of_node){.fdt=parent->fdt,.node=endpoint};
				return 0;
			}
			if(previous->fdt==parent->fdt&&previous->node==endpoint)
				return_next=true;
		}
	}
	return ENOENT;
}

static int phandle_cells(of_node*from,uint32_t phandle,const char*cells_name,of_node*provider){
	uint32_t cells;
	int r;
	if(unlikely(!cells_name))return -EINVAL;
	if((r=of_find_node_by_phandle(from,phandle,provider)))return -r;
	r=of_read_u32(provider,cells_name,&cells);
	if(r<0)return -EINVAL;
	if(cells>OF_MAX_PHANDLE_ARGS)return -E2BIG;
	return (int)cells;
}

static int phandle_parse_error(int error,bool count_only){
	return count_only?-error:error;
}

static int parse_phandle(
	of_node*node,const char*list_name,const char*cells_name,
	int fixed_cells,int index,of_phandle_args*out,bool count_only
){
	const fdt32_t*list;
	of_node provider;
	fdt tree;
	int len,pos=0,current=0,cells,r;
	uint32_t phandle;
	if(unlikely(!node||!list_name||index<0))
		return phandle_parse_error(EINVAL,count_only);
	if(unlikely(!(tree=of_node_get_fdt(node))))
		return phandle_parse_error(ENODEV,count_only);
	list=fdt_getprop(tree,node->node,list_name,&len);
	if(!list)return phandle_parse_error(len<0?ENOENT:EINVAL,count_only);
	if(len<0||len%(int)sizeof(*list))
		return phandle_parse_error(EINVAL,count_only);
	len/=(int)sizeof(*list);
	while(pos<len){
		phandle=fdt32_to_cpu(list[pos++]);
		if(phandle==0){
			if(current==index)
				return phandle_parse_error(ENOENT,count_only);
			current++;
			continue;
		}
		if(fixed_cells>=0){
			cells=fixed_cells;
			if(cells>OF_MAX_PHANDLE_ARGS)
				return phandle_parse_error(E2BIG,count_only);
			r=of_find_node_by_phandle(node,phandle,&provider);
			if(r)return phandle_parse_error(r,count_only);
		}else{
			cells=phandle_cells(node,phandle,cells_name,&provider);
			if(cells<0)return phandle_parse_error(-cells,count_only);
		}
		if(cells>len-pos)return phandle_parse_error(EINVAL,count_only);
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

int of_parse_phandle_with_args_by_name(
	of_node*node,const char*list_name,const char*cells_name,
	const char*names_name,const char*name,of_phandle_args*out
){
	fdt tree;
	int index;
	if(unlikely(!node||!names_name||!name))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(node))))return ENODEV;
	index=fdt_stringlist_search(tree,node->node,names_name,name);
	if(index<0)return ENOENT;
	return of_parse_phandle_with_args(node,list_name,cells_name,index,out);
}
