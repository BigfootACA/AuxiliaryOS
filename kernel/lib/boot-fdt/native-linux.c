/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<boot-fdt.h>
#include<libfdt.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>
#include<limits.h>

static uint64_t chosen_address(const void*tree,int chosen,const char*name){
	int length;
	const void*data=fdt_getprop(tree,chosen,name,&length);
	if(!data)return 0;
	if(length==4){
		fdt32_t value;
		memcpy(&value,data,sizeof(value));
		return fdt32_to_cpu(value);
	}
	if(length==8){
		fdt64_t value;
		memcpy(&value,data,sizeof(value));
		return fdt64_to_cpu(value);
	}
	return 0;
}

static bool node_enabled(const void*tree,int node){
	int length;
	const char*status=fdt_getprop(tree,node,"status",&length);
	if(!status||length<=0)return true;
	return !strcmp(status,"okay")||!strcmp(status,"ok");
}

static bool has_memory(const void*tree){
	int root=fdt_path_offset(tree,"/");
	if(root<0)return false;
	int address_cells=fdt_address_cells(tree,root),size_cells=fdt_size_cells(tree,root);
	if(address_cells<1||size_cells<1)return false;
	int node;
	fdt_for_each_subnode(node,tree,root){
		int length;
		const char*type=fdt_getprop(tree,node,"device_type",&length);
		const fdt32_t*reg;
		int tuple=address_cells+size_cells;
		int stride=tuple*sizeof(*reg);
		if(!type||length!=(int)sizeof("memory")||memcmp(type,"memory",length)||
			!node_enabled(tree,node)||!(reg=fdt_getprop(tree,node,"reg",&length))||
			length<stride||length%stride)continue;
		for(int at=0;at<length/(int)sizeof(*reg);at+=tuple){
			uint64_t size=0;
			for(int cell=0;cell<size_cells;cell++)
				size=(size<<32)|fdt32_to_cpu(reg[at+address_cells+cell]);
			if(size)return true;
		}
	}
	return false;
}

static bool cells_fit(uint64_t value,unsigned cells){
	if(!cells||cells>4)return false;
	return cells>1||value<=UINT32_MAX;
}

static void write_cells(fdt32_t*cells,unsigned count,uint64_t value){
	for(unsigned index=0;index<count;index++){
		cells[count-index-1]=cpu_to_fdt32((uint32_t)value);
		value>>=32;
	}
}

static int reserved_parent(void*tree,int*address_cells,int*size_cells){
	int parent=fdt_path_offset(tree,"/reserved-memory");
	if(parent==-FDT_ERR_NOTFOUND){
		parent=fdt_add_subnode(tree,0,"reserved-memory");
		if(parent<0)return -ENOSPC;
		if(fdt_setprop_u32(tree,parent,"#address-cells",*address_cells)||
			fdt_setprop_u32(tree,parent,"#size-cells",*size_cells)||
			fdt_setprop(tree,parent,"ranges",NULL,0))return -ENOSPC;
	}else if(parent<0)return -EINVAL;
	else{
		uint32_t cells;
		int length;
		const fdt32_t*property=fdt_getprop(tree,parent,"#address-cells",&length);
		if(property){
			if(length!=(int)sizeof(*property))return -EINVAL;
			memcpy(&cells,property,sizeof(cells));
			*address_cells=(int)fdt32_to_cpu(cells);
		}else if(length!=-FDT_ERR_NOTFOUND)return -EINVAL;
		property=fdt_getprop(tree,parent,"#size-cells",&length);
		if(property){
			if(length!=(int)sizeof(*property))return -EINVAL;
			memcpy(&cells,property,sizeof(cells));
			*size_cells=(int)fdt32_to_cpu(cells);
		}else if(length!=-FDT_ERR_NOTFOUND)return -EINVAL;
		if(*address_cells<1||*address_cells>4||*size_cells<1||*size_cells>4)return -EINVAL;
	}
	return parent;
}

int boot_fdt_native_reserve(void**tree,size_t*size,const boot_fdt_range*ranges,size_t count){
	if(!tree||!*tree||!size||!*size||(count&&!ranges))return EINVAL;
	if(!count)return 0;
	size_t old_size=fdt_totalsize(*tree);
	if(old_size>BOOT_FDT_MAX_SIZE-4096||count>(BOOT_FDT_MAX_SIZE-old_size-4096)/256)return E2BIG;
	size_t capacity=old_size+4096+count*256;
	void*copy=malloc(capacity);
	if(!copy)return ENOMEM;
	if(fdt_open_into(*tree,copy,capacity)){
		free(copy);
		return ENOMEM;
	}
	int root=fdt_path_offset(copy,"/");
	if(root<0){
		free(copy);
		return EINVAL;
	}
	int address_cells=fdt_address_cells(copy,root),size_cells=fdt_size_cells(copy,root);
	if(address_cells<1||address_cells>4||size_cells<1||size_cells>4){
		free(copy);
		return EINVAL;
	}
	int parent=reserved_parent(copy,&address_cells,&size_cells);
	if(parent<0){
		int error=-parent;
		free(copy);
		return error;
	}
	for(size_t index=0;index<count;index++){
		const boot_fdt_range*range=ranges+index;
		if(!range->size||range->base>UINT64_MAX-range->size||
			!cells_fit(range->base,address_cells)||!cells_fit(range->size,size_cells)){
			free(copy);
			return EOVERFLOW;
		}
		char name[32];
		snprintf(name,sizeof(name),"kexec-reserved@%llx",(unsigned long long)range->base);
		int node=fdt_add_subnode(copy,parent,name);
		fdt32_t reg[8];
		if(node<0){
			free(copy);
			return ENOSPC;
		}
		write_cells(reg,address_cells,range->base);
		write_cells(reg+address_cells,size_cells,range->size);
		if(fdt_setprop(copy,node,"reg",reg,(address_cells+size_cells)*sizeof(*reg))||
			fdt_setprop(copy,node,"no-map",NULL,0)){
			free(copy);
			return ENOSPC;
		}
	}
	if(fdt_pack(copy)){
		free(copy);
		return EINVAL;
	}
	void*old=*tree;
	*tree=copy;
	*size=fdt_totalsize(copy);
	free(old);
	return 0;
}

static int remove_old_reservations(void*tree,uint64_t old_tree,size_t tree_size,uint64_t initrd,uint64_t end){
	int count=fdt_num_mem_rsv(tree);
	if(count<0)return EINVAL;
	for(int index=count-1;index>=0;index--){
		uint64_t base,size;
		if(fdt_get_mem_rsv(tree,index,&base,&size))return EINVAL;
		bool source=old_tree!=UINT64_MAX&&base==old_tree&&size==tree_size;
		bool old_initrd=initrd&&end>initrd&&base==initrd&&
			(size==end-initrd||(end-initrd<=UINT64_MAX-4095&&size==((end-initrd+4095)&~UINT64_C(4095))));
		if((source||old_initrd)&&fdt_del_mem_rsv(tree,index))return EINVAL;
	}
	return 0;
}

int boot_fdt_native_copy(
	const void*source,size_t source_size,uint64_t source_physical,
	uint64_t initrd,size_t initrd_size,const char*commandline,void**out,size_t*out_size
){
	if(!source||!out||!out_size||source_size<sizeof(struct fdt_header))return EINVAL;
	*out=NULL;
	*out_size=0;
	if(fdt_check_full(source,source_size))return EINVAL;
	size_t tree_size=fdt_totalsize(source);
	size_t arguments=commandline?strnlen(commandline,BOOT_FDT_MAX_SIZE):0;
	if(tree_size>BOOT_FDT_MAX_SIZE-4096||arguments>BOOT_FDT_MAX_SIZE-4096-tree_size)return E2BIG;
	if(initrd_size&&(!initrd||initrd>UINT64_MAX-initrd_size))return EOVERFLOW;
	size_t capacity=tree_size+arguments+4096;
	void*tree=malloc(capacity);
	if(!tree)return ENOMEM;
	int error=EINVAL;
	if(fdt_open_into(source,tree,(int)capacity))goto fail;
	int chosen=fdt_path_offset(tree,"/chosen");
	if(chosen==-FDT_ERR_NOTFOUND)chosen=fdt_add_subnode(tree,0,"chosen");
	if(chosen<0)goto fail;
	uint64_t old_initrd=chosen_address(tree,chosen,"linux,initrd-start");
	uint64_t old_end=chosen_address(tree,chosen,"linux,initrd-end");
	if((error=remove_old_reservations(tree,source_physical,tree_size,old_initrd,old_end)))goto fail;
	static const char*const stale[]={
		"linux,initrd-start","linux,initrd-end","linux,uefi-system-table","linux,uefi-mmap-start","linux,uefi-mmap-size",
		"linux,uefi-mmap-desc-size","linux,uefi-mmap-desc-ver","kaslr-seed","rng-seed","linux,elfcorehdr",
		"linux,usable-memory-range","linux,ima-kexec-buffer","linux,kexec-dm-crypt-keys","bootargs",
	};
	for(size_t index=0;index<sizeof(stale)/sizeof(stale[0]);index++){
		int result=fdt_delprop(tree,chosen,stale[index]);
		if(result&&result!=-FDT_ERR_NOTFOUND)goto invalid;
	}
	if(commandline&&fdt_setprop_string(tree,chosen,"bootargs",commandline))goto invalid;
	if(initrd_size){
		if(fdt_setprop_u64(tree,chosen,"linux,initrd-start",initrd)||fdt_setprop_u64(tree,chosen,"linux,initrd-end",initrd+initrd_size))goto invalid;
		if(fdt_add_mem_rsv(tree,initrd,initrd_size))goto invalid;
	}
	if(!has_memory(tree)){
		error=ENOTSUP;
		goto fail;
	}
	if(fdt_pack(tree))goto invalid;
	*out_size=fdt_totalsize(tree);
	*out=tree;
	return 0;
invalid:
	error=EINVAL;
fail:
	free(tree);
	return error;
}

int boot_fdt_native_initrd(void*tree,uint64_t address,size_t size){
	if(!tree||!address||!size||address>UINT64_MAX-size)return EINVAL;
	if(fdt_check_full(tree,fdt_totalsize(tree)))return EINVAL;
	int chosen=fdt_path_offset(tree,"/chosen"),count=fdt_num_mem_rsv(tree);
	if(chosen<0||count<=0)return EINVAL;
	uint64_t previous=chosen_address(tree,chosen,"linux,initrd-start");
	uint64_t end=chosen_address(tree,chosen,"linux,initrd-end"),reserved,reserved_size;
	if(!previous||end<=previous||end-previous!=size)return EINVAL;
	if(fdt_get_mem_rsv(tree,count-1,&reserved,&reserved_size)||reserved!=previous||reserved_size!=size)return EINVAL;
	if(fdt_setprop_inplace_u64(tree,chosen,"linux,initrd-start",address))return EINVAL;
	if(fdt_setprop_inplace_u64(tree,chosen,"linux,initrd-end",address+size))return EINVAL;
	if(fdt_del_mem_rsv(tree,count-1)||fdt_add_mem_rsv(tree,address,size)||fdt_pack(tree))return EINVAL;
	return 0;
}
