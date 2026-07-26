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
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<readable.h>
#include<kernel/fdt.h>
#include<kernel/of.h>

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
