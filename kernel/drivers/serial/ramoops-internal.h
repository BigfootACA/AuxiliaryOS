/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H
#define _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H

#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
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
extern int ramoops_console_layout(struct device*dev,size_t total,size_t*offset,size_t*zone_size);
extern int ramoops_resolve_region(struct device*dev,uint64_t*physical,uint64_t*total);
extern void ramoops_buffer_write(struct ramoops_buffer*buffer,size_t capacity,const char*text,size_t length);
extern size_t ramoops_replay_format(
	const uint8_t*line,size_t length,char*text,size_t capacity
);
#ifdef CONFIG_FULL_SELFTEST
extern void ramoops_test_begin(struct ramoops_buffer*buffer,size_t capacity);
extern unsigned ramoops_test_end(void);
#endif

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
