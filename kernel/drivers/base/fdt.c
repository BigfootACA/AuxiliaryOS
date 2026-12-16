/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Flatted device tree blob base functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/mm/memory.h>
#include "path.h"

static struct fdt_reserved_alloc{
	struct fdt_reserved_alloc*next;
	fdt tree;
	int off;
	uint64_t base;
	uint64_t size;
}*fdt_reserved_allocs;

static struct fdt_reserved_alloc*fdt_find_reserved_alloc(fdt tree,int off){
	for(struct fdt_reserved_alloc*at=fdt_reserved_allocs;at;at=at->next)
		if(at->tree==tree&&at->off==off)return at;
	return NULL;
}

static bool fdt_reserved_overlap(uint64_t base,uint64_t size,uint64_t start,uint64_t length){
	return size&&length&&base<=UINT64_MAX-size&&start<=UINT64_MAX-length&&
		base<start+length&&start<base+size;
}

static bool fdt_ram_overlap(fdt fdt,uint64_t base,uint64_t size,uint64_t start,uint64_t length){
	uint64_t ram_base,ram_size,end;
	if(!size||!length||base>UINT64_MAX-size||start>UINT64_MAX-length)return false;
	end=base+size;
	if(fdt&&!fdt_check_header(fdt)){
		for(int i=0;fdt_get_memory(fdt,i,&ram_base,&ram_size);i++){
			if(!ram_size||ram_base>UINT64_MAX-ram_size)continue;
			uint64_t low=base>ram_base?base:ram_base;
			uint64_t high=end<ram_base+ram_size?end:ram_base+ram_size;
			if(low<high&&fdt_reserved_overlap(low,high-low,start,length))return true;
		}
	}
	return mm_uefi_ram_overlap(base,size,start,length);
}

static bool fdt_reserved_overlap_ram(fdt fdt,uint64_t base,uint64_t size,uint64_t start,uint64_t length){
	if(fdt_ram_overlap(fdt,base,size,start,length))return true;
	/* Keep bounded no-map windows conservative until the EFI map is imported. */
	return mm_uefi_map_pending()&&fdt_reserved_overlap(base,size,start,length);
}

static bool fdt_reserved_alloc_valid_with_parent(fdt tree,int parent,int off,uint64_t base,uint64_t size){
	uint64_t start,span,requested,alignment;
	if(!size)return false;
	for(int i=0;fdt_get_reserved_alloc_with_parent(tree,parent,off,i,&start,&span,&requested,&alignment);i++){
		if(size!=requested)continue;
		if(base<start||base>UINT64_MAX-size||base+size>start+span)continue;
		if(alignment&&base&(alignment-1U))continue;
		return true;
	}
	return false;
}

static bool fdt_reserved_alloc_valid(fdt tree,int off,uint64_t base,uint64_t size){
	int parent=fdt_parent_offset(tree,off);
	if(parent<0||parent!=fdt_path_offset(tree,"/reserved-memory"))return false;
	return fdt_reserved_alloc_valid_with_parent(tree,parent,off,base,size);
}

int fdt_getprop_u8(fdt fdt,int off,const char*name,int id,uint8_t*val){
	int length=0;
	const uint8_t*prop;
	if(val)*val=0;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	prop=fdt_getprop(fdt,off,name,&length);
	if(length<0)return length;
	if(length%sizeof(uint8_t)!=0)return -FDT_ERR_BADVALUE;
	if(id<0||id>=length/(int)sizeof(uint8_t))return -FDT_ERR_BADOFFSET;
	if(val)*val=prop[id];
	return 0;
}

int fdt_getprop_u16(fdt fdt,int off,const char*name,int id,uint16_t*val){
	int length=0;
	const uint16_t*prop;
	if(val)*val=0;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	prop=fdt_getprop(fdt,off,name,&length);
	if(length<0)return length;
	if(length%sizeof(uint16_t)!=0)return -FDT_ERR_BADVALUE;
	if(id<0||id>=length/(int)sizeof(uint16_t))return -FDT_ERR_BADOFFSET;
	if(val)*val=fdt16_to_cpu(prop[id]);
	return 0;
}

int fdt_getprop_u32(fdt fdt,int off,const char*name,int id,uint32_t*val){
	int length=0;
	const uint32_t*prop;
	if(val)*val=0;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	prop=fdt_getprop(fdt,off,name,&length);
	if(length<0)return length;
	if(length%sizeof(uint32_t)!=0)return -FDT_ERR_BADVALUE;
	if(id<0||id>=length/(int)sizeof(uint32_t))return -FDT_ERR_BADOFFSET;
	if(val)*val=fdt32_to_cpu(prop[id]);
	return 0;
}

int fdt_getprop_u64(fdt fdt,int off,const char*name,int id,uint64_t*val){
	int length=0;
	const uint64_t*prop;
	if(val)*val=0;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	prop=fdt_getprop(fdt,off,name,&length);
	if(length<0)return length;
	if(length%sizeof(uint64_t)!=0)return -FDT_ERR_BADVALUE;
	if(id<0||id>=length/(int)sizeof(uint64_t))return -FDT_ERR_BADOFFSET;
	if(val){
		fdt64_t value;
		memcpy(&value,(const uint8_t*)prop+id*sizeof(value),sizeof(value));
		*val=fdt64_to_cpu(value);
	}
	return 0;
}

int fdt_getprop_un(fdt fdt,int off,const char*name,int id,uintn_t*val){
	#if BIT_LEN==32
	return fdt_getprop_u32(fdt,off,name,id,(uint32_t*)val);
	#elif BIT_LEN==64
	return fdt_getprop_u64(fdt,off,name,id,(uint64_t*)val);
	#else
	#error unknown bit length
	#endif
}

int32_t fdt_get_address_cells(fdt fdt,int off){
	int parent=off;
	const int32_t*prop;
	int32_t length=0,ret=-1;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	do{
		prop=fdt_getprop(fdt,parent,"#address-cells",&length);
		if(prop)break;
		parent=of_parent_offset(fdt,parent);
	}while(parent>=0);
	if(prop&&length==4)ret=fdt32_to_cpu(*prop);
	else if(length<0)ret=length;
	return ret;
}

int32_t fdt_get_size_cells(fdt fdt,int off){
	int parent=off;
	const int32_t*prop;
	int32_t length=0,ret=-1;
	if(unlikely(!fdt))return -FDT_ERR_NOTFOUND;
	do{
		prop=fdt_getprop(fdt,parent,"#size-cells",&length);
		if(prop)break;
		parent=of_parent_offset(fdt,parent);
	}while(parent>=0);
	if(prop&&length==4)ret=fdt32_to_cpu(*prop);
	else if(length<0)ret=length;
	return ret;
}

static bool fdt_apply_cells(int32_t cell,uint64_t*out,const void*prop){
	union{
		fdt32_t f32;
		fdt64_t f64;
	}v;
	switch(cell){
		case 0:*out=0;return true;
		case 1:memcpy(&v.f32,prop,sizeof(v.f32));*out=fdt32_to_cpu(v.f32);return true;
		case 2:memcpy(&v.f64,prop,sizeof(v.f64));*out=fdt64_to_cpu(v.f64);return true;
		default:return false;
	}
}

bool fdt_get_reg_with_parent(fdt fdt,int off,int parent,int index,uint64_t*base,uint64_t*size){
	const void*prop;
	int32_t ac,sc,item,len=0;
	if(base)*base=0;
	if(size)*size=0;
	if(unlikely(!fdt||off<0||parent<0||index<0))return false;

	/* A reg tuple is encoded with its parent bus' cell widths.  The node's
	 * own values describe the address space of its children instead. */
	ac=fdt_get_address_cells(fdt,parent);
	sc=fdt_get_size_cells(fdt,parent);

	prop=fdt_getprop(fdt,off,"reg",&len);
	item=(ac+sc)*sizeof(int32_t);
	if(unlikely(item<=0))return false;
	if(unlikely(len<item))return false;

	// in range
	if(index>=len/item)return false;
	prop+=item*index;

	// calc memory base
	if(unlikely(base&&!fdt_apply_cells(ac,base,prop)))return false;
	prop+=ac*sizeof(fdt32_t);

	// calc memory size
	if(unlikely(size&&!fdt_apply_cells(sc,size,prop)))return false;
	prop+=sc*sizeof(fdt32_t);

	return true;
}

bool fdt_get_reg(fdt fdt,int off,int index,uint64_t*base,uint64_t*size){
	int parent;
	if(unlikely(!fdt||off<0||index<0))return false;
	if((parent=of_parent_offset(fdt,off))<0)return false;
	return fdt_get_reg_with_parent(fdt,off,parent,index,base,size);
}

bool fdt_get_reserved_alloc_with_parent(fdt fdt,int parent,int off,int index,uint64_t*base,uint64_t*length,uint64_t*size,uint64_t*alignment){
	const void*prop;
	uint64_t start,span,requested,align=0;
	int ac,sc,len,item;
	if(base)*base=0;
	if(length)*length=0;
	if(size)*size=0;
	if(alignment)*alignment=0;
	if(!fdt||parent<0||off<0||index<0||!fdt_is_enabled(fdt,off))return false;
	if(!fdt_is_enabled(fdt,parent))return false;
	if(fdt_getprop(fdt,off,"reg",&len))return false;
	if(len!=-FDT_ERR_NOTFOUND)return false;
	prop=fdt_getprop(fdt,parent,"ranges",&len);
	if(!prop||len)return false;
	ac=fdt_get_address_cells(fdt,parent);
	sc=fdt_get_size_cells(fdt,parent);
	if(ac<1||ac>2||sc<1||sc>2)return false;
	prop=fdt_getprop(fdt,off,"size",&len);
	if(!prop||len!=sc*(int)sizeof(fdt32_t)||!fdt_apply_cells(sc,&requested,prop)||!requested)return false;
	prop=fdt_getprop(fdt,off,"alignment",&len);
	if(prop){
		if(len!=sc*(int)sizeof(fdt32_t)||!fdt_apply_cells(sc,&align,prop))return false;
		if(!align||(align&(align-1U)))return false;
	}else if(len!=-FDT_ERR_NOTFOUND)return false;
	item=(ac+sc)*sizeof(fdt32_t);
	prop=fdt_getprop(fdt,off,"alloc-ranges",&len);
	if(!prop){
		if(len!=-FDT_ERR_NOTFOUND||index)return false;
		start=0,span=UINT64_MAX;
	}else{
		if(len<=0||len%item||index>=len/item)return false;
		prop+=item*index;
		if(!fdt_apply_cells(ac,&start,prop)||!fdt_apply_cells(sc,&span,prop+ac*sizeof(fdt32_t)))return false;
		if(!span||start>UINT64_MAX-span)return false;
	}
	if(base)*base=start;
	if(length)*length=span;
	if(size)*size=requested;
	if(alignment)*alignment=align;
	return true;
}

bool fdt_get_reserved_alloc(fdt fdt,int off,int index,uint64_t*base,uint64_t*length,uint64_t*size,uint64_t*alignment){
	int parent;
	if(base)*base=0;
	if(length)*length=0;
	if(size)*size=0;
	if(alignment)*alignment=0;
	if(!fdt||off<0||index<0||!fdt_is_enabled(fdt,off))return false;
	parent=fdt_parent_offset(fdt,off);
	if(parent<0||parent!=fdt_path_offset(fdt,"/reserved-memory"))return false;
	return fdt_get_reserved_alloc_with_parent(fdt,parent,off,index,base,length,size,alignment);
}

bool fdt_set_reserved_alloc(fdt fdt,int off,uint64_t base,uint64_t size){
	struct fdt_reserved_alloc*alloc=NULL;
	if(!fdt_reserved_alloc_valid(fdt,off,base,size))return false;
	if(!(alloc=fdt_find_reserved_alloc(fdt,off))){
		if(!(alloc=malloc(sizeof(*alloc))))return false;
		alloc->next=fdt_reserved_allocs;
		fdt_reserved_allocs=alloc;
	}
	alloc->tree=fdt,alloc->off=off,alloc->base=base,alloc->size=size;
	return true;
}

void fdt_clear_reserved_allocs(fdt fdt){
	struct fdt_reserved_alloc**at=&fdt_reserved_allocs,*alloc;
	while((alloc=*at)){
		if(alloc->tree!=fdt){
			at=&alloc->next;
			continue;
		}
		*at=alloc->next;
		free(alloc);
	}
}

int fdt_get_reserved_reg_with_parent(fdt fdt,int parent,int off,int index,uint64_t*base,uint64_t*size){
	const void*prop;
	uint64_t address=0,length=0,requested=0,alignment=0;
	struct fdt_reserved_alloc*alloc;
	int ac,sc,len,item;
	if(base)*base=0;
	if(size)*size=0;
	if(!fdt||parent<0||off<0||index<0)return -FDT_ERR_BADOFFSET;
	if(!fdt_is_enabled(fdt,off))return -FDT_ERR_NOTFOUND;
	if(!fdt_is_enabled(fdt,parent))return -FDT_ERR_NOTFOUND;
	ac=fdt_get_address_cells(fdt,parent);
	sc=fdt_get_size_cells(fdt,parent);
	if(ac<1||ac>2||sc<1||sc>2)return -FDT_ERR_BADNCELLS;
	item=(ac+sc)*sizeof(fdt32_t);
	prop=fdt_getprop(fdt,off,"reg",&len);
	if(prop){
		if(len<=0||len%item)return -FDT_ERR_BADVALUE;
		if(index>=len/item)return -FDT_ERR_NOTFOUND;
		prop+=index*item;
		if(!fdt_apply_cells(ac,&address,prop)||!fdt_apply_cells(sc,&length,prop+ac*sizeof(fdt32_t)))
			return -FDT_ERR_BADVALUE;
	}else{
		if(len!=-FDT_ERR_NOTFOUND)return len;
		if(index)return -FDT_ERR_NOTFOUND;
		prop=fdt_getprop(fdt,off,"size",&len);
		if(!prop){
			if(len!=-FDT_ERR_NOTFOUND)return len;
			prop=fdt_getprop(fdt,off,"alloc-ranges",&len);
			if(prop||len!=-FDT_ERR_NOTFOUND)return -FDT_ERR_BADVALUE;
			prop=fdt_getprop(fdt,off,"alignment",&len);
			if(prop||len!=-FDT_ERR_NOTFOUND)return -FDT_ERR_BADVALUE;
			prop=fdt_getprop(fdt,off,"iommu-addresses",&len);
			if(!prop||len<=0)return -FDT_ERR_BADVALUE;
			return -FDT_ERR_NOTFOUND;
		}
		if((alloc=fdt_find_reserved_alloc(fdt,off))&&
		   fdt_reserved_alloc_valid_with_parent(fdt,parent,off,alloc->base,alloc->size)
		){
			address=alloc->base;length=alloc->size;
			goto done;
		}
		if(!fdt_get_reserved_alloc_with_parent(fdt,parent,off,0,&address,&length,&requested,&alignment))
			return -FDT_ERR_BADVALUE;
		return -FDT_ERR_NOTFOUND;
	}
done:
	if (address > PHY_ADDR_MAX || length > UINT64_MAX - address ||
	    (length && length - 1 > PHY_ADDR_MAX - address) ||
	    (length && address + length > UINT64_MAX - (PAGE_SIZE - 1U))) {
		return -FDT_ERR_BADVALUE;
	}
	if(base)*base=address;
	if(size)*size=length;
	return 0;
}

bool fdt_reserved_range_nomap(fdt fdt,int off,uint64_t base,uint64_t size){
	const void*prop;
	uint64_t start,length;
	struct fdt_reserved_alloc*alloc;
	int parent,ac,sc,len;
	if(!size||base>UINT64_MAX-size||!fdt||off<0||!fdt_is_enabled(fdt,off))return false;
	parent=fdt_parent_offset(fdt,off);
	if(parent<0||parent!=fdt_path_offset(fdt,"/reserved-memory"))return false;
	if(!fdt_is_enabled(fdt,parent)||!fdt_getprop(fdt,off,"no-map",NULL))return false;
	ac=fdt_get_address_cells(fdt,parent);
	sc=fdt_get_size_cells(fdt,parent);
	if(ac<1||ac>2||sc<1||sc>2)return false;
	prop=fdt_getprop(fdt,off,"reg",&len);
	if(prop){
		for(int index=0;!fdt_get_reserved_reg_with_parent(fdt,parent,off,index,&start,&length);index++)
			if(fdt_reserved_overlap(base,size,start,length))return true;
		return false;
	}
	if(len!=-FDT_ERR_NOTFOUND)return false;
	alloc=fdt_find_reserved_alloc(fdt,off);
	if(alloc&&fdt_reserved_alloc_valid_with_parent(fdt,parent,off,alloc->base,alloc->size))
		return fdt_reserved_overlap(base,size,alloc->base,alloc->size);
	for(int index=0;fdt_get_reserved_alloc_with_parent(fdt,parent,off,index,&start,&length,NULL,NULL);index++){
		if(start==0&&length==UINT64_MAX)continue;
		if(fdt_reserved_overlap_ram(fdt,base,size,start,length))return true;
	}
	return false;
}

int fdt_get_reserved_reg(fdt fdt,int off,int index,uint64_t*base,uint64_t*size){
	int parent;
	if(base)*base=0;
	if(size)*size=0;
	if(!fdt||off<0||index<0)return -FDT_ERR_BADOFFSET;
	if(!fdt_is_enabled(fdt,off))return -FDT_ERR_NOTFOUND;
	parent=fdt_parent_offset(fdt,off);
	if(parent<0)return parent;
	if(parent!=fdt_path_offset(fdt,"/reserved-memory"))return -FDT_ERR_BADOFFSET;
	return fdt_get_reserved_reg_with_parent(fdt,parent,off,index,base,size);
}

bool fdt_range_memory(fdt fdt,uint64_t base,uint64_t size){
	return fdt_ram_overlap(fdt,base,size,base,size);
}

bool fdt_get_ranges(fdt fdt,int off,int index,uint64_t*base,uint64_t*target,uint64_t*size){
	const void*prop;
	int parent;
	int32_t pc=-1,ac=-1,sc=-1,item,len=0;
	if(base)*base=0;
	if(target)*target=0;
	if(size)*size=0;
	if(unlikely(!fdt||off<0||index<0))return false;

	// load address cells and size cells
	if(ac<=0)ac=fdt_get_address_cells(fdt,off);
	if(sc<=0)sc=fdt_get_size_cells(fdt,off);
	if((parent=of_parent_offset(fdt,off))>=0)
		pc=fdt_get_address_cells(fdt,parent);

	prop=fdt_getprop(fdt,off,"ranges",&len);
	item=(pc+ac+sc)*sizeof(int32_t);
	if(unlikely(item<=0))return false;
	if(unlikely(len<item))return false;

	// in range
	if(index>=len/item)return false;
	prop+=item*index;

	// calc range base
	if(unlikely(base&&!fdt_apply_cells(ac,base,prop)))return false;
	prop+=ac*sizeof(fdt32_t);

	// calc range target
	if(unlikely(target&&!fdt_apply_cells(pc,target,prop)))return false;
	prop+=pc*sizeof(fdt32_t);

	// calc range size
	if(unlikely(size&&!fdt_apply_cells(sc,size,prop)))return false;
	prop+=sc*sizeof(fdt32_t);

	return true;
}

bool fdt_get_memory(fdt fdt,int index,uint64_t*base,uint64_t*size){
	int root,node;
	if(unlikely(!fdt||index<0))return false;
	root=of_path_offset(fdt,"/");
	if(unlikely(root<0))return false;
	for(node=fdt_first_subnode(fdt,root);node>=0;node=fdt_next_subnode(fdt,node)){
		const char*type;
		int len,tuples,item;
		type=fdt_getprop(fdt,node,"device_type",&len);
		if(!type||len!=(int)sizeof("memory")||
			memcmp(type,"memory",sizeof("memory"))||
			!fdt_is_enabled(fdt,node))continue;
		item=(fdt_get_address_cells(fdt,root)+
			fdt_get_size_cells(fdt,root))*sizeof(fdt32_t);
		if(item<=0)return false;
		const void*reg=fdt_getprop(fdt,node,"reg",&len);
		if(!reg||len<0||len%item)return false;
		tuples=len/item;
		if(index>=tuples){
			index-=tuples;
			continue;
		}
		return fdt_get_reg_with_parent(fdt,node,root,index,base,size);
	}
	return false;
}

/*
 * Read one of the linux,initrd-* properties. Device tree cells are always
 * big endian, and bootloaders write them as either one 32 bit or one 64 bit
 * cell depending on the platform, so both widths have to be accepted.
 */
static bool fdt_get_initrd_addr(fdt fdt,int node,const char*prop,uint64_t*out){
	int l=0;
	const void*data;
	if(unlikely(!(data=fdt_getprop(fdt,node,prop,&l))))return false;
	switch(l){
		case sizeof(uint32_t):*out=fdt32_to_cpu(*(const fdt32_t*)data);break;
		case sizeof(uint64_t):{
			fdt64_t value;
			memcpy(&value,data,sizeof(value));*out=fdt64_to_cpu(value);break;
		}
		default:return false;
	}
	return true;
}

bool fdt_get_initrd(fdt fdt,void**initrd,size_t*size){
	int node;
	uint64_t start=0,end=0;
	if(unlikely(!fdt))return false;
	node=of_path_offset(fdt,"/chosen");
	if(unlikely(node<0))return false;
	if(!fdt_get_initrd_addr(fdt,node,"linux,initrd-start",&start))return false;
	if(!fdt_get_initrd_addr(fdt,node,"linux,initrd-end",&end))return false;
	// an initrd runs from start to end, so start has to be below end
	if(unlikely(start>=end||end>UINTPTR_MAX||end-start>SIZE_MAX))return false;
	if(initrd)*initrd=(void*)(uintptr_t)start;
	if(size)*size=(size_t)(end-start);
	return true;
}

bool fdt_is_enabled(fdt fdt,int off){
	int len;
	const char*str;
	char buffer[64];
	if(unlikely(!fdt||off<0))return false;
	if(!(str=fdt_stringlist_get(
		fdt,off,"status",0,&len
	)))return true;
	memzero(buffer,sizeof(buffer));
	strncpy(buffer,str,MIN(sizeof(buffer)-1,(size_t)len));
	return
		strcasecmp(buffer,"ok")==0||
		strcasecmp(buffer,"okay")==0;
}
