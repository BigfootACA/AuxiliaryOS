/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_SECONDARY_H
#define ARCH_ARM64_SECONDARY_H

#define SECONDARY_CPU_ID       0x00
#define SECONDARY_CPU_INDEX    0x08
#define SECONDARY_STACK_PHYS   0x10
#define SECONDARY_STACK_VIRT   0x18
#define SECONDARY_TTBR0        0x20
#define SECONDARY_TTBR1        0x28
#define SECONDARY_TCR          0x30
#define SECONDARY_MAIR         0x38
#define SECONDARY_VIRT_OFFSET  0x40
#define SECONDARY_STACK_SIZE   0x48

#ifndef _ASM_FILE
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>

typedef struct arm64_secondary_args{
	uint64_t cpu_id;
	uint64_t cpu_index;
	uint64_t stack_phys;
	uint64_t stack_virt;
	uint64_t ttbr0;
	uint64_t ttbr1;
	uint64_t tcr;
	uint64_t mair;
	uint64_t virt_offset;
	uint64_t stack_size;
}arm64_secondary_args;

/* Keep firmware cache granules away from state the boot CPU still writes. */
typedef struct arm64_secondary_data{
	arm64_secondary_args args;
	uint8_t padding[PAGE_SIZE-sizeof(arm64_secondary_args)];
}cdecl_attr(aligned(PAGE_SIZE)) arm64_secondary_data;

#define SECONDARY_OFFSET(field,offset) \
	static_assert(offsetof(arm64_secondary_args,field)==offset,"secondary "#field" offset")
SECONDARY_OFFSET(cpu_id,SECONDARY_CPU_ID);
SECONDARY_OFFSET(cpu_index,SECONDARY_CPU_INDEX);
SECONDARY_OFFSET(stack_phys,SECONDARY_STACK_PHYS);
SECONDARY_OFFSET(stack_virt,SECONDARY_STACK_VIRT);
SECONDARY_OFFSET(ttbr0,SECONDARY_TTBR0);
SECONDARY_OFFSET(ttbr1,SECONDARY_TTBR1);
SECONDARY_OFFSET(tcr,SECONDARY_TCR);
SECONDARY_OFFSET(mair,SECONDARY_MAIR);
SECONDARY_OFFSET(virt_offset,SECONDARY_VIRT_OFFSET);
SECONDARY_OFFSET(stack_size,SECONDARY_STACK_SIZE);
#undef SECONDARY_OFFSET
static_assert(sizeof(arm64_secondary_data)==PAGE_SIZE,"secondary data isolation");
static_assert(_Alignof(arm64_secondary_data)==PAGE_SIZE,"secondary data alignment");

static inline void arm64_secondary_publish(
	arm64_secondary_data*data,const arm64_secondary_args*args,
	void(*flush)(void*,size_t)
){
	data->args=*args;
	flush(data,sizeof(*data));
}

extern arm64_secondary_data arm64_secondary_boot;
struct cpu;
extern void arm64_secondary_prepare(struct cpu*c);
#endif
#endif
