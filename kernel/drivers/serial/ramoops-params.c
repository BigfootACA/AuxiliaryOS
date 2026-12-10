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
#include<kernel/core/kexec.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/memory.h>
#include<platform.h>
#include"ramoops-internal.h"

static uint64_t ramoops_tree_data[256];
static fdt ramoops_tree=ramoops_tree_data;
static bool ramoops_ready;
static struct ramoops_params ramoops_pending;
static bool ramoops_deferred;
/* The live map is built before the scheduler, so a static snapshot is safe. */
static memory_map ramoops_snapshot[MEM_MAP_MAX];

static int ramoops_digit(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

int ramoops_parse_number(const char*text,uint64_t*value){
	const char*s=text;
	uint64_t parsed=0;
	unsigned base=10;
	int digit;
	if(!text||!value||!text[0]||text[0]=='-')return EINVAL;
	if(*s=='+')s++;
	if(s[0]=='0'&&(s[1]=='x'||s[1]=='X'))base=16,s+=2;
	else if(s[0]=='0'&&s[1])base=8;
	if(!*s)return EINVAL;
	for(;*s;s++){
		if((digit=ramoops_digit(*s))<0||(unsigned)digit>=base)return EINVAL;
		if(parsed>(UINT64_MAX-(unsigned)digit)/base)return ERANGE;
		parsed=parsed*base+(unsigned)digit;
	}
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

/* A zero-length bank is an EFI transport placeholder, not RAM. */
bool ramoops_has_fdt_ram(fdt tree){
	uint64_t base,len;
	for(int i=0;fdt_get_memory(tree,i,&base,&len);i++)if(len>0)return true;
	return false;
}

/* Linux fs/pstore/ram.c takes its region from a reserved-memory node and
 * drivers/of/fdt.c keeps such carveouts out of the ordinary memory map. A
 * ramoops range may cover a reserved (or no-map) carveout or RAM that the
 * caller is about to reserve itself: never MMIO, the kernel image, a hole,
 * or pages the buddy allocator already owns. */
static bool ramoops_ram_kind(const memory_map*item){
	if(!item->size||!item->flags.bits.readable||!item->flags.bits.writable)return false;
	return item->type==MEM_AVAILABLE||item->type==MEM_FIRMWARE||item->type==MEM_RESERVED;
}

int ramoops_check_ram_range(fdt tree,const memory_map*map,size_t count,
	uint64_t base,uint64_t size
){
	uint64_t end,at,next,bank,len;
	if(!tree||!base||!size||base>PHY_ADDR_MAX||size-1>PHY_ADDR_MAX-base)return EINVAL;
	if(size>UINT64_MAX-(PAGE_SIZE-1))return ERANGE;
	end=base+size;
	if(ramoops_has_fdt_ram(tree)){
		for(at=base;at<end;){
			next=at;
			for(int i=0;fdt_get_memory(tree,i,&bank,&len);i++)
				if(len>0&&bank<=at&&len<=UINT64_MAX-bank&&bank+len>next)next=bank+len;
			if(next==at)return ENODEV;
			at=next;
		}
	}
	/* A transport-only EFI tree has no usable bank; the live map is RAM. */
	if(!count)return 0;
	if(!map)return EINVAL;
	for(at=base;at<end;){
		const memory_map*item=NULL;
		for(size_t i=0;i<count;i++)if(
			map[i].base<=at&&map[i].size<=UINT64_MAX-map[i].base&&
			map[i].base+map[i].size>at
		){item=&map[i];break;}
		if(!item||!ramoops_ram_kind(item))return ENODEV;
		if(item->base+item->size>=end)break;
		at=item->base+item->size;
	}
	return 0;
}

static int ramoops_defer(const struct ramoops_params*params,fdt tree){
	void*initrd=NULL;
	size_t initrd_size=0;
	int r;
	if((r=ramoops_params_build(params,ramoops_tree_data,sizeof(ramoops_tree_data))))return r;
	if(ramoops_overlaps(params,(uintptr_t)image_phy_start,(uintptr_t)kernel_end-(uintptr_t)kernel_start)||
		(fdt_phy_address&&ramoops_overlaps(params,(uintptr_t)fdt_phy_address,fdt_totalsize(fdt_address))))return EBUSY;
	if(fdt_get_initrd(fdt_address,&initrd,&initrd_size)&&
		ramoops_overlaps(params,(uintptr_t)initrd,initrd_size))return EBUSY;
	/* Validate FDT-described RAM now; an EFI transport tree has no usable
	 * bank yet and is checked against the live map in mm_phy_init(). */
	if((r=ramoops_check_ram_range(tree,NULL,0,
		params->mem_address,params->mem_size)))return r;
	ramoops_pending=*params;
	ramoops_deferred=true;
	/* The generated boot-serial source becomes usable only after the live
	 * map has validated the deferred reservation. */
	ramoops_ready=false;
	return 0;
}

static int ramoops_validate_live(fdt tree,const memory_map*map,size_t count){
	if(!ramoops_deferred)return ENOENT;
	return ramoops_check_ram_range(tree,map,count,
		ramoops_pending.mem_address,ramoops_pending.mem_size);
}

static void ramoops_publish(void){
	ramoops_deferred=false;
	ramoops_ready=true;
}

void ramoops_reserve_live(void){
	size_t count=0;
	struct ramoops_params params;
	int r;
	if(!ramoops_deferred)return;
	params=ramoops_pending;
	if((r=mm_inventory_copy_map(ramoops_snapshot,MEM_MAP_MAX,&count)))goto failed;
	if((r=ramoops_validate_live(fdt_address,ramoops_snapshot,count)))goto failed;
	if((r=mm_add_phy_mem_simple("ramoops-params",MEM_RESERVED,
		params.mem_address,params.mem_size,MEM_FLAG_RW)))goto failed;
	if(mm_phy_map_capacity_active())return;
	if((r=kexec_reserve_physical(params.mem_address,params.mem_size)))
		log_warn("cannot publish ramoops reservation for kexec: %s",strerror(r));
	ramoops_publish();
	log_info("reserved 0x%"FMT_H64" bytes at 0x%"FMT_H64,params.mem_size,params.mem_address);
	return;
failed:
	if(mm_phy_map_capacity_active()){
		ramoops_ready=false;
		ramoops_deferred=false;
		mm_phy_map_capacity_clear_error();
		log_warn("disable ramoops during capacity preflight: %s",strerror(r));
		return;
	}
	ramoops_ready=false;
	ramoops_deferred=false;
	log_error("invalid ramoops parameters: %s",strerror(r));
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
	if(ramoops_ready||ramoops_deferred)return;
	if((r=ramoops_read_params(&params))!=0)goto failed;
	if(!params.mem_size)return;
	/* The page allocator is not initialized during early command line setup. */
	if((r=ramoops_defer(&params,fdt_address))!=0)goto failed;
	return;
failed:
	ramoops_ready=false;
	log_error("invalid ramoops parameters: %s",strerror(r));
}

REGISTER_EARLY_CMDLINE(ramoops_params){
	.key="ramoops.mem_size=",
	.type=cmd_cb_str,
	.callback.func=ramoops_setup_params,
};

static fdt*ramoops_boot_source(const char*selection){
	if(!ramoops_ready||strcmp(selection,"ramoops"))return NULL;
	/* A ramoops device that normal probing already found is not a second one. */
	if(device_find_by_driver_id("ramoops"))return NULL;
	return &ramoops_tree;
}
REGISTER_BOOT_SERIAL_SOURCE(ramoops_params,ramoops_boot_source);

bool ramoops_test_source_ready(const char*selection){
	return ramoops_boot_source(selection)!=NULL;
}

bool ramoops_test_idle(void){
	return !ramoops_ready&&!ramoops_deferred;
}

int ramoops_test_defer(fdt tree,const struct ramoops_params*params){
	if(!tree||!params)return EINVAL;
	if(ramoops_ready||ramoops_deferred)return EBUSY;
	return ramoops_defer(params,tree);
}

int ramoops_test_validate_live(fdt tree,const memory_map*map,size_t count){
	return ramoops_validate_live(tree,map,count);
}

void ramoops_test_publish(void){
	ramoops_publish();
}

void ramoops_test_reset(void){
	ramoops_ready=false;
	ramoops_deferred=false;
	memzero(&ramoops_pending,sizeof(ramoops_pending));
	memzero(ramoops_tree_data,sizeof(ramoops_tree_data));
}
