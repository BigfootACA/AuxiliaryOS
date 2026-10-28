/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H
#define _KERNEL_DRIVERS_SERIAL_RAMOOPS_INTERNAL_H

#include<errno.h>
#include<stdint.h>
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

static inline int ramoops_mapping_for_type(uint32_t mem_type,struct ramoops_mapping*out){
	if(!out||mem_type>2U)return EINVAL;
	out->type=MEM_RESERVED;
	out->flags.num=MEM_FLAG_RW;
	if(mem_type==1U)out->flags.num|=MEM_FLAG_UNBUFFERED;
	if(mem_type==2U)out->type=MEM_KERNEL,out->flags.num|=MEM_FLAG_WRITE_THROUGH;
	return 0;
}

#endif
