/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<secondary.h>
#include<mmu.h>
#include<platform.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>

arm64_secondary_data arm64_secondary_boot;

void arm64_secondary_prepare(cpu*c){
	arm64_secondary_args args={
		.cpu_id=c->cpu_id,
		.cpu_index=c->index,
		.stack_phys=(uintn_t)c->stack_phys_start,
		.stack_virt=(uintn_t)c->stack_virt_start,
		/* Used by its physical address: the pages below may be elsewhere. */
		.stack_size=PAGE_SIZE,
		.ttbr0=(uintn_t)mmu_linear_table,
		.virt_offset=(uintn_t)secondary_cpu_entry-
			mm_virt_to_phys((uintn_t)secondary_cpu_entry),
	};
	/* Snapshot the active configuration, not firmware-era cached globals. */
	asm volatile("mrs %0, ttbr1_el1":"=r"(args.ttbr1));
	asm volatile("mrs %0, tcr_el1":"=r"(args.tcr));
	asm volatile("mrs %0, mair_el1":"=r"(args.mair));
	args.ttbr1&=PHY_ADDR_MAX&~(PAGE_SIZE-1);
	args.tcr&=~BIT(7); /* Enable the bootstrap identity walk (EPD0). */
	cache_wb_inv_data(c->stack_virt_mem,c->stack_size);
	arm64_secondary_publish(&arm64_secondary_boot,&args,cache_wb_inv_data);
}
