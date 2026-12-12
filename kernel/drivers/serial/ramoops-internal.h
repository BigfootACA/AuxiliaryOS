/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H
#define _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H

#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/mm/memory.h>

#define RAMOOPS_SIG UINT32_C(0x43474244)

struct ramoops_buffer{
	uint32_t sig;
	volatile uint32_t start;
	volatile uint32_t size;
	uint8_t data[];
};

struct ramoops_mapping{
	mem_type type;
	memory_map_flags flags;
};

struct device;
struct ramoops_params{
	uint64_t mem_address,mem_size;
	uint32_t console_size,record_size,pmsg_size,ftrace_size,ecc,mem_type;
};

extern int ramoops_parse_number(const char*text,uint64_t*value);
extern bool ramoops_has_fdt_ram(fdt tree);
/* Validate a ramoops reservation against the live physical memory map.
 * The map is caller supplied so the self test can drive EFI-only fixtures. */
extern int ramoops_check_ram_range(fdt tree,const memory_map*map,size_t count,
	uint64_t base,uint64_t size);
extern int ramoops_params_build(const struct ramoops_params*params,void*tree,size_t size);
/* Boot-source gating is driven by the same deferral path used by the early
 * command line handler, so the self test can cover EFI-only trees. */
extern bool ramoops_test_source_ready(const char*selection);
extern bool ramoops_test_idle(void);
extern int ramoops_test_defer(fdt tree,const struct ramoops_params*params);
extern int ramoops_test_validate_live(fdt tree,const memory_map*map,size_t count);
extern void ramoops_test_publish(void);
extern void ramoops_test_reset(void);
extern int ramoops_resolve_region(struct device*dev,uint64_t*physical,uint64_t*total);
extern void ramoops_buffer_write(struct ramoops_buffer*buffer,size_t capacity,const char*text,size_t length);
extern size_t ramoops_replay_format(
	const uint8_t*line,size_t length,char*text,size_t capacity
);
#ifdef CONFIG_FULL_SELFTEST
extern void ramoops_test_begin(struct ramoops_buffer*buffer,size_t capacity);
extern unsigned ramoops_test_end(void);
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

static size_t ramoops_round_size(uint32_t value){
	if(!value)return 0;
	return (size_t)U(1)<<(31U-(unsigned)__builtin_clz(value));
}

static int ramoops_read_size(device*dev,const char*name,size_t*value){
	const fdt32_t*raw;
	fdt tree;
	int length;
	if(!dev||!name||!value||!dev->of.fdt)return EINVAL;
	tree=*dev->of.fdt;
	*value=0;
	raw=fdt_getprop(tree,dev->of.node,name,&length);
	if(!raw)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length!=(int)sizeof(*raw))return EINVAL;
	*value=ramoops_round_size(fdt32_to_cpu(*raw));
	return 0;
}

static bool ramoops_legacy_layout(device*dev){
	fdt tree;
	const char*name;
	int parent,length;
	if(!dev||!dev->of.fdt||(tree=*dev->of.fdt)==NULL||
		(parent=fdt_parent_offset(tree,dev->of.node))<0)return false;
	name=fdt_get_name(tree,parent,&length);
	return !name||strcmp(name,"reserved-memory")!=0;
}

static int ramoops_console_layout(device*dev,size_t total,size_t*offset,
	size_t*zone_size){
	size_t record,console,ftrace,pmsg,dump,count,size;
	fdt tree;
	uint32_t ecc=0;
	int r;
	if(!dev||!dev->of.fdt||!total||!offset||!zone_size)return EINVAL;
	tree=*dev->of.fdt;
	if((r=ramoops_read_size(dev,"record-size",&record)))return r;
	if((r=ramoops_read_size(dev,"console-size",&console)))return r;
	if((r=ramoops_read_size(dev,"ftrace-size",&ftrace)))return r;
	if((r=ramoops_read_size(dev,"pmsg-size",&pmsg)))return r;
	const fdt32_t*ecc_raw=fdt_getprop(tree,dev->of.node,"ecc-size",&r);
	if(ecc_raw){
		if(r!=(int)sizeof(*ecc_raw))return EINVAL;
		ecc=fdt32_to_cpu(*ecc_raw);
	}else if(r!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(ecc)return ENOTSUP;
	if(ramoops_legacy_layout(dev)&&record&&!console&&!ftrace&&!pmsg)
		console=record,pmsg=record;
	if(!console&&!record&&!ftrace&&pmsg)console=pmsg,pmsg=0;
	if(console>total||ftrace>total-console||pmsg>total-console-ftrace)return ENOSPC;
	dump=total-console-ftrace-pmsg;
	*offset=0;
	if(record){
		if(!(count=dump/record))return ENOSPC;
		size=(dump/count)&~(size_t)1;
		if(!size||count>SIZE_MAX/size)return EOVERFLOW;
		*offset=count*size;
	}
	if(!console||console<=sizeof(struct ramoops_buffer))return ENODEV;
	if(*offset>total-console)return ENOSPC;
	*zone_size=console;
	return 0;
}

#pragma GCC diagnostic pop

static inline int ramoops_mapping_for_type(uint32_t mem_type,struct ramoops_mapping*out){
	if(!out||mem_type>2U)return EINVAL;
	out->type=MEM_RESERVED;
	out->flags.num=MEM_FLAG_RW;
	if(mem_type==0U)out->flags.num|=MEM_FLAG_UNCACHED;
	if(mem_type==1U)out->flags.num|=MEM_FLAG_UNBUFFERED;
	if(mem_type==2U)out->type=MEM_KERNEL,out->flags.num|=MEM_FLAG_WRITE_THROUGH;
	return 0;
}

#endif
