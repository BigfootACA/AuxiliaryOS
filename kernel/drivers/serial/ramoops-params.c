/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ramoops-params"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<platform.h>
#include"ramoops-internal.h"

static uint64_t ramoops_tree_data[256];
static fdt ramoops_tree=ramoops_tree_data;
static bool ramoops_ready;

int ramoops_parse_number(const char*text,uint64_t*value){
	char*end;
	unsigned long long parsed;
	if(!text||!value||!text[0]||text[0]=='-')return EINVAL;
	errno=0;
	parsed=strtoull(text,&end,0);
	if(errno)return errno;
	if(end==text||*end)return EINVAL;
	*value=parsed;
	return 0;
}

int ramoops_params_build(const struct ramoops_params*params,void*tree,size_t size){
	device dev={0};
	fdt blob=tree;
	fdt64_t reg[2];
	size_t offset,zone_size;
	int node,r;
	if(!params||!tree||size>INT_MAX)return EINVAL;
	if(!params->mem_address||!params->mem_size||params->mem_address%PAGE_SIZE||
		params->mem_size%PAGE_SIZE||params->mem_address>PHY_ADDR_MAX||
		params->mem_size>PHY_ADDR_MAX-params->mem_address||params->mem_size>SIZE_MAX)return ERANGE;
	if(params->ecc)return ENOTSUP;
	if(params->mem_type>2U)return EINVAL;
	if(fdt_create_empty_tree(tree,(int)size))return ENOSPC;
	if(fdt_setprop_u32(tree,0,"#address-cells",2)||
		fdt_setprop_u32(tree,0,"#size-cells",2))return ENOSPC;
	if((node=fdt_add_subnode(tree,0,"reserved-memory"))<0)return ENOSPC;
	if(fdt_setprop_u32(tree,node,"#address-cells",2)||
		fdt_setprop_u32(tree,node,"#size-cells",2)||
		fdt_setprop(tree,node,"ranges",NULL,0))return ENOSPC;
	if((node=fdt_add_subnode(tree,node,"ramoops"))<0)return ENOSPC;
	reg[0]=cpu_to_fdt64(params->mem_address);
	reg[1]=cpu_to_fdt64(params->mem_size);
	if(fdt_setprop_string(tree,node,"compatible","ramoops")||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg)))return ENOSPC;
	if(fdt_setprop_u32(tree,node,"console-size",params->console_size)||
		fdt_setprop_u32(tree,node,"record-size",params->record_size)||
		fdt_setprop_u32(tree,node,"pmsg-size",params->pmsg_size)||
		fdt_setprop_u32(tree,node,"ftrace-size",params->ftrace_size)||
		fdt_setprop_u32(tree,node,"mem-type",params->mem_type))return ENOSPC;
	dev.of.fdt=&blob;
	dev.of.node=node;
	if((r=ramoops_console_layout(&dev,(size_t)params->mem_size,&offset,&zone_size))!=0)return r;
	return 0;
}

static bool ramoops_overlaps(const struct ramoops_params*params,uint64_t base,uint64_t size){
	return size&&(base>UINT64_MAX-size||
		(params->mem_address<base+size&&base<params->mem_address+params->mem_size));
}

static int ramoops_reserve(const struct ramoops_params*params){
	uint64_t base,size,at=params->mem_address,end=at+params->mem_size;
	void*initrd=NULL;
	size_t initrd_size=0;
	if(ramoops_overlaps(params,(uintptr_t)image_phy_start,(uintptr_t)kernel_end-(uintptr_t)kernel_start)||
		(fdt_phy_address&&ramoops_overlaps(params,(uintptr_t)fdt_phy_address,fdt_totalsize(fdt_address))))return EBUSY;
	if(fdt_get_initrd(fdt_address,&initrd,&initrd_size)&&
		ramoops_overlaps(params,(uintptr_t)initrd,initrd_size))return EBUSY;
	while(at<end){
		uint64_t next=at;
		for(int i=0;fdt_get_memory(fdt_address,i,&base,&size);i++)
			if(base<=at&&size<=UINT64_MAX-base&&base+size>next)next=base+size;
		if(next==at)return ENODEV;
		at=next;
	}
	return mm_add_phy_mem_simple("ramoops-params",MEM_RESERVED,
		params->mem_address,params->mem_size,MEM_FLAG_RW);
}

static int ramoops_read_params(struct ramoops_params*params){
	static const struct{
		const char*name;
		size_t offset,size;
	}fields[]={
		#define FIELD(_name) {"ramoops."#_name,offsetof(struct ramoops_params,_name),sizeof(params->_name)}
		FIELD(mem_address),FIELD(mem_size),FIELD(console_size),FIELD(record_size),
		FIELD(pmsg_size),FIELD(ftrace_size),FIELD(ecc),FIELD(mem_type),
		#undef FIELD
	};
	char text[CMDLINE_VALUE_MAX];
	uint64_t value;
	int r;
	*params=(struct ramoops_params){
		.console_size=4096,.record_size=4096,.pmsg_size=4096,.ftrace_size=4096,
	};
	for(unsigned i=0;i<ARRAY_SIZE(fields);i++){
		if(!cmdline_get_value(text,sizeof(text),fields[i].name))continue;
		if((r=ramoops_parse_number(text,&value))!=0)return r;
		if(fields[i].size==sizeof(uint32_t)){
			if(value>UINT32_MAX)return ERANGE;
			*(uint32_t*)((uint8_t*)params+fields[i].offset)=(uint32_t)value;
		}else *(uint64_t*)((uint8_t*)params+fields[i].offset)=value;
	}
	return 0;
}

static void ramoops_setup_params(cmdline_argument*argument){
	struct ramoops_params params;
	int r;
	(void)argument;
	if(ramoops_ready)return;
	if((r=ramoops_read_params(&params))!=0)goto failed;
	if(!params.mem_size)return;
	if((r=ramoops_params_build(&params,ramoops_tree_data,sizeof(ramoops_tree_data)))!=0)goto failed;
	/* The page allocator is not initialized during early command line setup. */
	if((r=ramoops_reserve(&params))!=0)goto failed;
	ramoops_ready=true;
	log_info("reserved 0x%"FMT_H64" bytes at 0x%"FMT_H64,params.mem_size,params.mem_address);
	return;
failed:
	log_error("invalid ramoops parameters: %s",strerror(r));
}

REGISTER_EARLY_CMDLINE(ramoops_params){
	.key="ramoops.mem_size=",
	.type=cmd_cb_str,
	.callback.func=ramoops_setup_params,
};

static fdt*ramoops_boot_source(const char*selection){
	return ramoops_ready&&!strcmp(selection,"ramoops")?&ramoops_tree:NULL;
}
REGISTER_BOOT_SERIAL_SOURCE(ramoops_params,ramoops_boot_source);
